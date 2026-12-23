// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/CompiledModule.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Roots.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <runtime/Host.hpp>
#include <runtime/HostFunctions.hpp>
#include <runtime/Interrupts.hpp>
#include <runtime/RuntimeModule.hpp>
#include <runtime/Session.hpp>
#include <runtime/SessionHost.hpp>
#include <runtime/TestEngine.hpp>
#include <typedtree/Tree.hpp>

namespace api = isoline::api;

using namespace endo::runtime;
using endo::codegen::CompiledModule;
using endo::typedtree::Mark;
using endo::typedtree::MarkKind;
using endo::typedtree::SourceRange;

namespace
{

/// What every module here starts with: the types, and the imports from the session.
constexpr auto Imports = std::string_view { R"(
  (type $program (func))
  (type $string (array (mut i8)))
  (type $cell (struct (field i64) (field (ref null $cell))))
  (import "host" "write" (func $write (param i32 (ref array))))
  (import "module" "number" (global $module i32))
  (import "runtime" "failure" (tag $failure (param i32 i32)))
  (import "runtime" "exit" (tag $exit (param i32)))
  (import "runtime" "countdown" (global $countdown (mut i32)))
  (import "runtime" "check" (func $check))
  (import "runtime" "begin_cleanup" (func $begin_cleanup))
  (import "runtime" "begin_unwinding_cleanup" (func $begin_unwinding_cleanup))
  (import "runtime" "end_cleanup" (func $end_cleanup))
  (import "runtime" "cleaned" (func $cleaned))
)" };

/// Functions that programs here call.
constexpr auto Helpers = std::string_view { R"(
  (tag $foreign)
  (data $texts "hello\0acleaning\0acleaned\0a")
  (func $hello
    (call $write (i32.const 0) (array.new_data $string $texts (i32.const 0) (i32.const 6))))
  ;; Makes $count iterations, or runs for ever if it is 0. Asks for Ctrl-C at every 1,024th.
  (func $loop (param $count i32)
    (loop $next
      (global.set $countdown (i32.sub (global.get $countdown) (i32.const 1)))
      (if (i32.eqz (global.get $countdown)) (then (call $check)))
      (local.set $count (i32.sub (local.get $count) (i32.const 1)))
      (br_if $next (local.get $count))))
  ;; Asks for Ctrl-C twice between its two lines.
  (func $cleanup
    (call $write (i32.const 0) (array.new_data $string $texts (i32.const 6) (i32.const 9)))
    (call $loop (i32.const 2048))
    (call $write (i32.const 0) (array.new_data $string $texts (i32.const 15) (i32.const 8))))
  ;; Runs $body, then the cleanup.
  (func $guarded (param $body (ref $program))
    (block $unwinding (result exnref)
      (try_table (catch_all_ref $unwinding) (call_ref $program (local.get $body)))
      (call $begin_cleanup) (call $cleanup) (call $end_cleanup) (call $cleaned)
      (return))
    (call $begin_unwinding_cleanup) (call $cleanup) (call $end_cleanup)
    (throw_ref))
  (func $returns)
  (func $fails (throw $failure (global.get $module) (i32.const 1)))
  (func $exits (throw $exit (i32.const 3)))
  (func $spins (call $loop (i32.const 0)))
  (elem declare func $returns $fails $exits $spins)
)" };

/// Two marks for each file, to tell apart: the lines of @p file 's are 10 times @p line and one more.
std::vector<Mark> marksAt(uint32_t line)
{
    auto const at = [](uint32_t row) {
        return SourceRange { .line = row, .column = 5, .endLine = row, .endColumn = 9 };
    };
    return {
        Mark { .kind = MarkKind::Overflow, .range = at(10 * line) },
        Mark { .kind = MarkKind::Index, .range = at((10 * line) + 1) },
    };
}

/// What a module is besides its code.
struct Description
{
    std::string_view name;               ///< Its name; empty for a script.
    std::string_view file = "main.endo"; ///< Its file.
    std::string_view imports;            ///< Imports besides Imports.
    uint32_t line = 1;                   ///< Where its marks are; see marksAt().
};

/// Assembles WebAssembly text.
std::vector<std::byte> assemble(std::string const& text)
{
    auto bytes = isoline::text::compileText(text, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    return { bytes->begin(), bytes->end() };
}

/// A module as the compiler would make it.
/// @param body Its definitions, `main` among them.
/// @param description The rest.
CompiledModule compiled(std::string_view body, Description const& description = {})
{
    return CompiledModule {
        .name = std::string { description.name },
        .file = std::string { description.file },
        .bytes = assemble(std::format("(module {} {} {} {})", Imports, description.imports, Helpers, body)),
        .positions = {},
        .localNames = {},
        .marks = marksAt(description.line),
    };
}

/// A script that does nothing but run @p instructions.
CompiledModule script(std::string_view instructions)
{
    return compiled(std::format(R"((func (export "main") {}))", instructions));
}

/// A host that notes what is written, and whose user presses Ctrl-C as the test says.
class TestHost final: public Host
{
  public:
    /// Ends a program that does not stop when it should have.
    static constexpr auto MostQuestions = std::size_t { 100 };

    /// Starts anew.
    /// @param presses At which questions for Ctrl-C, counted from 0, it was pressed.
    void reset(std::vector<std::size_t> presses = {})
    {
        _presses = std::move(presses);
        _questions = 0;
        output.clear();
        errors.clear();
    }

    endo::platform::WriteResult write(Stream stream, std::string_view text) noexcept override
    {
        (stream == Stream::Output ? output : errors) += text;
        if (onWrite)
            onWrite();
        return written;
    }

    endo::platform::WriteResult flush() noexcept override { return written; }

    [[nodiscard]] CtrlC takeInterrupt() noexcept override
    {
        auto const question = _questions++;
        return question > MostQuestions || std::ranges::contains(_presses, question) ? CtrlC::Pressed
                                                                                     : CtrlC::NotPressed;
    }

    std::string output;            ///< What was written to standard output.
    std::string errors;            ///< What was written to standard error.
    std::function<void()> onWrite; ///< Called after each write, if set.
    /// What each write ends with.
    endo::platform::WriteResult written = endo::platform::WriteResult::Complete;

  private:
    std::vector<std::size_t> _presses;
    std::size_t _questions = 0;
};

/// Options for each engine: the rest of the test runs once with each.
SessionOptions eachEngine()
{
    auto options = SessionOptions {};
    options.engine = GENERATE(EngineKind::Interpreter, EngineKind::Compiled);
    return options;
}

/// Options for each engine, with and without garbage collection at every host function.
SessionOptions eachWay()
{
    auto options = eachEngine();
    options.collectGarbage = GENERATE(GarbageCollection::WhenNeeded, GarbageCollection::AtHostCalls);
    return options;
}

/// A session; skips the test where its engine cannot run on this machine.
Session createOrSkip(SessionOptions const& options, Host& host)
{
    std::ignore =
        testing::runtimeOrSkip(options.engine == EngineKind::Compiled ? api::ExecutionEngine::Compiled
                                                                      : api::ExecutionEngine::Interpreter);

    auto session = Session::create(options, host);
    INFO((session ? std::string {} : session.error()));
    REQUIRE(session.has_value());
    return *std::move(session);
}

/// An ending, or the error of the session, in words, so that a failed check shows it.
std::string text(std::expected<Ending, std::string> const& ending)
{
    if (!ending)
        return "error: " + ending.error();
    return std::visit(core::Overloaded {
                          [](Completed const&) { return std::string { "completed" }; },
                          [](Failure const& failure) {
                              return std::format("{} at {}:{}:{}-{}:{}",
                                                 toString(failure.kind),
                                                 failure.file,
                                                 failure.range.line,
                                                 failure.range.column,
                                                 failure.range.endLine,
                                                 failure.range.endColumn);
                          },
                          [](RuntimeFailure const& failure) { return "failure: " + failure.message; },
                          [](endo::runtime::Failed const& failed) {
                              return std::format("failed {}: {}", failed.code, failed.message);
                          },
                          [](Exited const& exited) { return std::format("exit {}", exited.code); },
                          [](Cancelled const&) { return std::string { "cancelled" }; },
                          [](NobodyReads const&) { return std::string { "nobody reads" }; },
                          [](LimitReached const&) { return std::string { "limit reached" }; },
                          [](Abandoned const& abandoned) { return "abandoned: " + abandoned.reason; },
                      },
                      *ending);
}

/// A host function without results for tests.
/// @param name Its name.
/// @param params Its parameters.
/// @param body What it does with the session's services, its context and its arguments.
template <typename Body>
HostFunction hostFunction(std::string_view name, std::vector<api::ValueType> params, Body body)
{
    return HostFunction {
        .name = std::string { name },
        .type = api::FuncType { .params = std::move(params), .results = {} },
        .make =
            [body](HostServices services) {
                return api::makeHostFunction(
                    [body, services](api::HostContext& context,
                                     std::span<api::Value const> args,
                                     std::span<api::Value> /*results*/) noexcept
                        -> std::expected<void, api::Abrupt> { return body(services, context, args); });
            },
    };
}

/// A reference that is not null, to anything of the kind @p heap.
api::ValueType referenceTo(isoline::binary::AbstractHeapType heap)
{
    return api::ValueType { .kind = api::ValueKind::Ref,
                            .nullable = isoline::binary::Nullable::No,
                            .heap = { .kind = heap } };
}

/// The host function `call_back`, which calls the function it gets.
HostFunction callingBack()
{
    return hostFunction("call_back",
                        { referenceTo(isoline::binary::AbstractHeapType::Func) },
                        [](HostServices, api::HostContext& context, std::span<api::Value const> args) {
                            return callBack(context, std::get<api::Ref>(args.front()));
                        });
}

} // namespace

TEST_CASE("Session.normal_end")
{
    auto host = TestHost {};
    auto session = createOrSkip(eachWay(), host);
    CHECK(text(session.run(script("(call $hello)"))) == "completed");
    CHECK(host.output == "hello\n");
    CHECK(host.errors.empty());

    // Any number of scripts can have the empty name.
    CHECK(text(session.run(script("(call $hello)"))) == "completed");
    CHECK(host.output == "hello\nhello\n");

    // Text with characters of two, three and four bytes, and an empty one, which is written, too.
    host.reset();
    auto writes = 0;
    host.onWrite = [&writes] {
        ++writes;
    };
    CHECK(text(session.run(compiled(R"(
        (data $text "\c3\bc\e2\82\ac\f0\9f\98\80\0a")
        (func (export "main")
          (call $write (i32.const 0) (array.new_data $string $text (i32.const 0) (i32.const 10)))
          (call $write (i32.const 0) (array.new_fixed $string 0)))
        )")))
          == "completed");
    CHECK(host.output == "\u00fc\u20ac\U0001F600\n");
    CHECK(writes == 2);
}

TEST_CASE("Session.failure_names_file_and_mark")
{
    auto host = TestHost {};
    auto session = createOrSkip(eachWay(), host);
    REQUIRE(text(session.run(compiled(R"((func (export "main")) (export "check" (func $fails)))",
                                      { .name = "lib", .file = "lib.endo", .line = 2 })))
            == "completed");

    // The second module calls the first, whose check fails.
    CHECK(text(session.run(compiled(R"((func (export "main") (call $check_lib)))",
                                    { .imports = R"((import "lib" "check" (func $check_lib)))" })))
          == "index at lib.endo:21:5-21:9");
    // The checks of the third are its own.
    CHECK(text(session.run(script("(throw $failure (global.get $module) (i32.const 0))")))
          == "overflow at main.endo:10:5-10:9");
}

TEST_CASE("Session.exit_code")
{
    auto host = TestHost {};
    auto session = createOrSkip(eachWay(), host);
    CHECK(text(session.run(script("(call $guarded (ref.func $exits))"))) == "exit 3");
    CHECK(host.output == "cleaning\ncleaned\n");
    CHECK(text(session.run(script("(throw $exit (i32.const -1))"))) == "exit -1");
}

TEST_CASE("Session.interrupt_ends_a_loop")
{
    auto host = TestHost {};
    auto session = createOrSkip(eachWay(), host);
    host.reset({ 0 });
    CHECK(text(session.run(script("(call $guarded (ref.func $spins))"))) == "cancelled");
    CHECK(host.output == "cleaning\ncleaned\n");
    CHECK(host.errors.empty());
}

TEST_CASE("Session.a_program_that_nobody_reads_is_stopped")
{
    auto host = TestHost {};
    auto session = createOrSkip(eachWay(), host);
    host.written = endo::platform::WriteResult::Closed;
    CHECK(text(session.run(script("(call $hello) (call $guarded (ref.func $spins))"))) == "nobody reads");
    CHECK(host.output == "hello\ncleaning\ncleaned\n");
    CHECK(host.errors.empty());

    host.reset();
    host.written = endo::platform::WriteResult::Complete;
    CHECK(text(session.run(script("(call $hello)"))) == "completed");
}

TEST_CASE("Session.a_kept_function_does_not_notice_that_nobody_reads")
{
    auto host = TestHost {};
    host.written = endo::platform::WriteResult::Closed;
    auto sessionHost = SessionHost { host };
    CHECK(sessionHost.write(Stream::Output, "a") == endo::platform::WriteResult::Closed);
    sessionHost.setMode(SessionHost::Mode::Detached);
    CHECK(sessionHost.write(Stream::Output, "b") == endo::platform::WriteResult::Complete);
    CHECK(sessionHost.write(Stream::Error, "c") == endo::platform::WriteResult::Complete);
    CHECK(sessionHost.flush() == endo::platform::WriteResult::Complete);
}

TEST_CASE("Session.interrupt_during_cleanup")
{
    auto host = TestHost {};
    auto session = createOrSkip(eachWay(), host);

    SECTION("a second press before the cleanup starts counts together with the first")
    {
        host.reset({ 0, 1 });
        CHECK(text(session.run(script("(call $guarded (ref.func $spins))"))) == "cancelled");
        CHECK(host.output == "cleaning\ncleaned\n");
        CHECK(host.errors.empty());
    }
    SECTION("a press ends a program that had ended normally, after its cleanup")
    {
        host.reset({ 0 });
        CHECK(text(session.run(script("(call $guarded (ref.func $returns)) (call $hello)"))) == "cancelled");
        CHECK(host.output == "cleaning\ncleaned\n");
        CHECK(host.errors == Interrupts::Warning);
    }
    SECTION("a press does not replace a failure")
    {
        host.reset({ 1 });
        CHECK(text(session.run(script("(call $guarded (ref.func $fails))")))
              == "index at main.endo:11:5-11:9");
        CHECK(host.output == "cleaning\ncleaned\n");
        CHECK(host.errors == Interrupts::Warning);
    }
    SECTION("a second press abandons the cleanup, and the next program is warned anew")
    {
        host.reset({ 0, 2, 3 });
        CHECK(text(session.run(script("(call $guarded (ref.func $spins))")))
              == "abandoned: the cleanup was abandoned after Ctrl-C");
        CHECK(host.output == "cleaning\n");
        CHECK(host.errors == Interrupts::Warning);

        host.reset({ 0, 2 });
        CHECK(text(session.run(script("(call $guarded (ref.func $spins))"))) == "cancelled");
        CHECK(host.output == "cleaning\ncleaned\n");
        CHECK(host.errors == Interrupts::Warning);
    }
}

TEST_CASE("Session.usable_after_a_trap")
{
    auto host = TestHost {};
    auto options = eachWay();
    options.limits.maxGcHeapBytes = uint64_t { 1 } << 20U;
    auto session = createOrSkip(options, host);

    CHECK(text(session.run(script("(call $guarded (ref.func $returns)) (unreachable)")))
          == "abandoned: unreachable");
    CHECK(text(session.run(compiled(R"((func $forever (export "main") (call $forever) (call $forever)))")))
          == "abandoned: out of stack");
    CHECK(text(session.run(script(R"((local $list (ref null $cell))
              (loop $next
                (local.set $list (struct.new $cell (i64.const 1) (local.get $list)))
                (br $next)))")))
          == "abandoned: out of memory");
    // A trap in a cleanup leaves the runtime module in the middle of one, unless the session repairs that.
    CHECK(text(session.run(script("(call $begin_cleanup) (unreachable)"))) == "abandoned: unreachable");

    host.reset({ 0 });
    CHECK(text(session.run(script("(call $spins)"))) == "cancelled");
    CHECK(host.errors.empty());
    CHECK(text(session.run(script("(call $hello)"))) == "completed");
}

TEST_CASE("Session.a_trap_while_a_module_is_linked_is_an_ending")
{
    auto host = TestHost {};
    auto options = eachWay();
    options.limits.maxGcHeapBytes = uint64_t { 1 } << 20U;
    auto session = createOrSkip(options, host);
    CHECK(text(session.run(compiled(R"((func (export "main"))
              (global (ref $string) (array.new_default $string (i32.const 4000000))))")))
          == "abandoned: out of memory");
    // A prompt command that ends like this could not be run at all: not even its types count.
    auto typed = compiled(R"((func (export "main"))
              (global (ref $string) (array.new_default $string (i32.const 4000000))))");
    typed.name = "session:1";
    typed.session.emplace();
    auto const ended = session.run(std::move(typed));
    CHECK(text(ended) == "abandoned: out of memory");
    CHECK(!session.definitions().has_value());
    CHECK(!session.isLoaded("session:1"));
    CHECK(text(session.run(compiled(R"((func (export "main"))
              (func $start (call $begin_cleanup) (unreachable)) (start $start))")))
          == "abandoned: unreachable");
    host.reset({ 0 });
    CHECK(text(session.run(script("(call $spins)"))) == "cancelled");
    CHECK(host.errors.empty());
}

TEST_CASE("Session.a_module_that_trapped_while_it_was_linked_keeps_its_number")
{
    auto host = TestHost {};
    auto session = createOrSkip(eachWay(), host);
    REQUIRE(
        text(session.run(compiled(
            R"((func (export "main")) (global (export "f") (mut (ref null $program)) (ref.null $program)))",
            { .name = "lib" })))
        == "completed");
    auto const imports = std::string_view { R"((import "lib" "f" (global $f (mut (ref null $program)))))" };

    // The module leaves a function of its own in the first one before it traps.
    CHECK(text(session.run(compiled(R"((func (export "main"))
              (func $start (global.set $f (ref.func $fails)) (unreachable)) (start $start))",
                                    { .file = "broken.endo", .imports = imports, .line = 3 })))
          == "abandoned: unreachable");
    CHECK(text(session.run(compiled(R"((func (export "main") (call_ref $program (global.get $f))))",
                                    { .imports = imports })))
          == "index at broken.endo:31:5-31:9");
}

TEST_CASE("Session.a_cleanup_left_open_does_not_reach_the_next_program")
{
    auto host = TestHost {};
    auto session = createOrSkip(eachWay(), host);
    // Faulty code: it leaves the cleanup without `end_cleanup`.
    CHECK(text(session.run(script("(call $begin_cleanup) (throw $exit (i32.const 3))"))) == "exit 3");

    host.reset({ 0 });
    CHECK(text(session.run(script("(call $spins)"))) == "cancelled");
    CHECK(host.errors.empty());
}

TEST_CASE("Session.modules_share_types")
{
    auto host = TestHost {};
    auto session = createOrSkip(eachWay(), host);
    REQUIRE(text(session.run(compiled(R"(
        (global $numbers (export "numbers") (mut (ref null $cell)) (ref.null $cell))
        (func (export "main") (local $n i64)
          (local.set $n (i64.const 100))
          (loop $next
            (global.set $numbers (struct.new $cell (local.get $n) (global.get $numbers)))
            (local.set $n (i64.sub (local.get $n) (i64.const 1)))
            (br_if $next (i64.ne (local.get $n) (i64.const 0)))))
        )",
                                      { .name = "numbers" })))
            == "completed");
    CHECK(text(session.run(compiled(R"(
        (func (export "main") (local $list (ref null $cell)) (local $sum i64)
          (local.set $list (global.get $numbers))
          (loop $next
            (local.set $sum (i64.add (local.get $sum) (struct.get $cell 0 (local.get $list))))
            (local.set $list (struct.get $cell 1 (local.get $list)))
            (br_if $next (i32.eqz (ref.is_null (local.get $list)))))
          (throw $exit (i32.wrap_i64 (local.get $sum))))
        )",
                                    { .imports = R"((import "numbers" "numbers"
                                                     (global $numbers (mut (ref null $cell)))))" })))
          == "exit 5050");
}

TEST_CASE("Session.a_module_that_does_not_fit_is_an_error")
{
    auto host = TestHost {};
    auto session = createOrSkip(eachEngine(), host);
    REQUIRE(text(session.run(compiled(R"((func (export "main")) (func (export "f") (param i32)))",
                                      { .name = "lib", .file = "lib.endo" })))
            == "completed");
    auto const importing = [&](std::string_view imports) {
        return text(session.run(compiled(R"((func (export "main") (call $hello)))", { .imports = imports })));
    };

    CHECK(importing(R"((import "nowhere" "f" (func)))")
          == "error: main.endo: nothing provides 'f' of module 'nowhere'");
    CHECK(importing(R"((import "lib" "g" (func)))")
          == "error: main.endo: nothing provides 'g' of module 'lib'");
    CHECK(importing(R"((import "host" "nothing" (func)))")
          == "error: main.endo: nothing provides 'nothing' of module 'host'");
    CHECK(importing(R"((import "runtime" "nothing" (func)))")
          == "error: main.endo: nothing provides 'nothing' of module 'runtime'");
    CHECK(importing(R"((import "module" "name" (global i32)))")
          == "error: main.endo: nothing provides 'name' of module 'module'");
    CHECK(importing(R"((import "lib" "f" (func (param i64))))")
          == "error: main.endo: 'f' of module 'lib' has another type than expected");
    CHECK(importing(R"((import "lib" "f" (global i32)))")
          == "error: main.endo: nothing provides 'f' of module 'lib'");
    CHECK(host.output.empty());

    CHECK(text(session.run(compiled(""))) == "error: main.endo: the module has no program 'main'");
    CHECK(text(session.run(compiled(R"((func (export "main") (param i32)))")))
          == "error: main.endo: the module has no program 'main'");
    CHECK(text(session.run(CompiledModule { .file = "broken.endo", .bytes = { std::byte { 1 } } }))
              .starts_with("error: broken.endo: "));

    for (auto const* const name: { "lib", "runtime", "host", "module" })
        CHECK(text(session.run(compiled(R"((func (export "main")))", { .name = name })))
              == std::format("error: main.endo: there is a module '{}' already", name));

    CHECK(importing(R"((import "lib" "f" (func (param i32))))") == "completed");
}

TEST_CASE("Session.a_module_that_failed_can_be_loaded_again")
{
    auto host = TestHost {};
    auto session = createOrSkip(eachEngine(), host);
    auto const lib = [](std::string_view program) {
        return compiled(std::format(R"((func (export "main") {}) (func (export "f")))", program),
                        { .name = "lib", .file = "lib.endo" });
    };
    auto const user =
        compiled(R"((func (export "main") (call $f)))", { .imports = R"((import "lib" "f" (func $f)))" });

    CHECK(text(session.run(lib("(call $fails)"))) == "index at lib.endo:11:5-11:9");
    CHECK(text(session.run(user)) == "error: main.endo: nothing provides 'f' of module 'lib'");
    CHECK(text(session.run(lib(""))) == "completed");
    CHECK(text(session.run(user)) == "completed");
}

TEST_CASE("Session.a_fault_of_module_or_host_is_an_error_and_no_ending")
{
    auto host = TestHost {};
    auto session = createOrSkip(eachWay(), host);

    CHECK(text(session.run(script("(throw $foreign)")))
          == "error: main.endo: the program threw an exception of its own");
    CHECK(text(session.run(script("(throw $failure (i32.const 99) (i32.const 0))")))
          == "error: main.endo: the program failed at mark 0 of module 99, which does not exist");
    CHECK(text(session.run(script("(throw $failure (global.get $module) (i32.const 2))")))
          == "error: main.endo: the program failed at mark 2 of module 2, which does not exist");
    CHECK(text(session.run(script(
              "(call $begin_cleanup) (call $write (i32.const 7) (array.new_default $string (i32.const 1)))")))
          == "error: main.endo: host function 'write': there is no stream 7");

    // The cleanup that was under way is over.
    host.reset({ 0 });
    CHECK(text(session.run(script("(call $spins)"))) == "cancelled");
}

TEST_CASE("Session.a_callback_passes_every_ending_on")
{
    auto host = TestHost {};
    auto options = eachWay();
    options.moreHostFunctions = { callingBack() };
    auto session = createOrSkip(options, host);
    // Main calls the host, which calls $inner.
    auto const throughHost = [&](std::string_view inner, std::vector<std::size_t> presses = {}) {
        host.reset(std::move(presses));
        return text(session.run(compiled(std::format(R"(
            (func $inner {})
            (func $outer (call $call_back (ref.func $inner)) (call $hello))
            (elem declare func $inner $outer)
            (func (export "main") (call $guarded (ref.func $outer)))
            )",
                                                     inner),
                                         { .imports = R"((import "host" "call_back"
                                                          (func $call_back (param (ref func)))))" })));
    };

    CHECK(throughHost("") == "completed");
    CHECK(host.output == "hello\ncleaning\ncleaned\n");

    // Nothing after the call runs, but the cleanup around it does.
    CHECK(throughHost("(call $fails)") == "index at main.endo:11:5-11:9");
    CHECK(host.output == "cleaning\ncleaned\n");
    CHECK(throughHost("(call $exits)") == "exit 3");
    CHECK(host.output == "cleaning\ncleaned\n");
    CHECK(throughHost("(call $spins)", { 0 }) == "cancelled");
    CHECK(host.output == "cleaning\ncleaned\n");
    CHECK(throughHost("(call $guarded (ref.func $spins))", { 0 }) == "cancelled");
    CHECK(host.output == "cleaning\ncleaned\ncleaning\ncleaned\n");

    CHECK(throughHost("(unreachable)") == "abandoned: unreachable");
    CHECK(host.output.empty());
    CHECK(throughHost("") == "completed");
}

TEST_CASE("Session.a_cleanup_can_call_back")
{
    auto host = TestHost {};
    auto options = eachWay();
    options.moreHostFunctions = { callingBack() };
    auto session = createOrSkip(options, host);
    // Main runs $body, then a cleanup that calls the host, which calls $inner, and says hello.
    auto const run =
        [&](std::string_view body, std::string_view inner, std::vector<std::size_t> presses = {}) {
            host.reset(std::move(presses));
            return text(session.run(compiled(std::format(R"(
            (func $body {})
            (func $inner {})
            (func $calling_cleanup (call $call_back (ref.func $inner)) (call $hello))
            (elem declare func $inner)
            (func (export "main") (local $exception exnref)
              (block $unwinding (result exnref)
                (try_table (catch_all_ref $unwinding) (call $body))
                (call $begin_cleanup)
                (block $threw (result exnref)
                  (try_table (catch_all_ref $threw) (call $calling_cleanup))
                  (call $end_cleanup) (call $cleaned)
                  (return))
                (call $end_cleanup)
                (throw_ref))
              (local.set $exception)
              (call $begin_unwinding_cleanup)
              (block $threw (try_table (catch_all $threw) (call $calling_cleanup)))
              (call $end_cleanup)
              (throw_ref (local.get $exception)))
            )",
                                                         body,
                                                         inner),
                                             { .imports = R"((import "host" "call_back"
                                                          (func $call_back (param (ref func)))))" })));
        };
    // Asks for Ctrl-C twice.
    auto const slow = std::string_view { "(call $loop (i32.const 2048))" };

    SECTION("that ends normally")
    {
        CHECK(run("", "(call $hello)") == "completed");
        CHECK(host.output == "hello\nhello\n");
        CHECK(run("(call $exits)", "(call $hello)") == "exit 3");
        CHECK(host.output == "hello\nhello\n");
    }
    SECTION("that fails, which ends the cleanup but does not replace what is under way")
    {
        CHECK(run("", "(call $fails)") == "index at main.endo:11:5-11:9");
        CHECK(host.output.empty());
        CHECK(run("(call $exits)", "(call $fails)") == "exit 3");
        CHECK(host.output.empty());
    }
    SECTION("while Ctrl-C is pressed once: the cleanup goes on, then the program is cancelled")
    {
        CHECK(run("", slow, { 0 }) == "cancelled");
        CHECK(host.output == "hello\n");
        CHECK(host.errors == Interrupts::Warning);
        CHECK(run("(call $spins)", slow, { 0, 2 }) == "cancelled");
        CHECK(host.output == "hello\n");
        CHECK(host.errors == Interrupts::Warning);
    }
    SECTION("while Ctrl-C is pressed twice: the cleanup is abandoned")
    {
        CHECK(run("", slow, { 0, 1 }) == "abandoned: the cleanup was abandoned after Ctrl-C");
        CHECK(host.output.empty());
        CHECK(host.errors == Interrupts::Warning);
        CHECK(run("(call $spins)", slow, { 0, 2, 3 }) == "abandoned: the cleanup was abandoned after Ctrl-C");
        CHECK(host.output.empty());
        CHECK(run("", "") == "completed");
        CHECK(host.output == "hello\n");
    }
}

TEST_CASE("Session.garbage_is_collected_at_every_host_function_if_asked_for")
{
    auto host = TestHost {};
    auto collections = std::vector<uint64_t> {};
    auto options = eachWay();
    options.moreHostFunctions = {
        hostFunction("count",
                     {},
                     [&collections](HostServices, api::HostContext& context, std::span<api::Value const>)
                         -> std::expected<void, api::Abrupt> {
                         collections.push_back(context.store().completedCollections());
                         return {};
                     }),
    };
    auto session = createOrSkip(options, host);
    CHECK(text(session.run(compiled(R"((func (export "main") (call $count) (call $count)))",
                                    { .imports = R"((import "host" "count" (func $count)))" })))
          == "completed");
    REQUIRE(collections.size() == 2);
    CHECK(collections[1] - collections[0]
          == (options.collectGarbage == GarbageCollection::AtHostCalls ? 1 : 0));
}

TEST_CASE("Session.a_handle_left_behind_is_found")
{
    auto host = TestHost {};
    auto kept = std::vector<api::OwnedRoot> {};
    auto options = eachWay();
    options.moreHostFunctions = {
        hostFunction("keep",
                     { referenceTo(isoline::binary::AbstractHeapType::Array) },
                     [&kept](HostServices services, api::HostContext&, std::span<api::Value const> args)
                         -> std::expected<void, api::Abrupt> {
                         kept.push_back(services.store.own(std::get<api::Ref>(args.front())).value());
                         return {};
                     }),
        hostFunction("look",
                     { referenceTo(isoline::binary::AbstractHeapType::Array) },
                     [](HostServices services, api::HostContext&, std::span<api::Value const> args)
                         -> std::expected<void, api::Abrupt> {
                         std::ignore = services.store.own(std::get<api::Ref>(args.front())).value();
                         return {};
                     }),
    };
    auto session = createOrSkip(options, host);
    auto const calling = [&](std::string_view name) {
        return text(session.run(compiled(
            R"((func (export "main") (call $f (array.new_default $string (i32.const 1)))))",
            { .imports = std::format(R"((import "host" "{}" (func $f (param (ref array)))))", name) })));
    };

    CHECK(calling("look") == "completed");
    CHECK(calling("keep")
          == (options.collectGarbage == GarbageCollection::AtHostCalls
                  ? "error: main.endo: host function 'keep': handles left behind: 1"
                  : "completed"));
    CHECK(calling("look") == "completed");
}

TEST_CASE("Session.a_host_cannot_run_a_module_while_one_runs")
{
    auto host = TestHost {};
    auto session = createOrSkip(eachEngine(), host);
    auto inner = std::string {};
    host.onWrite = [&] {
        inner = text(session.run(CompiledModule { .file = "inner.endo" }));
    };
    CHECK(text(session.run(script("(call $hello)"))) == "completed");
    CHECK(inner == "error: inner.endo: another program is still running");
}

TEST_CASE("Session.defaults")
{
    CHECK(SessionOptions {}.limits.maxInstances == 1'000'000);
    CHECK(SessionOptions {}.collectGarbage == GarbageCollection::WhenNeeded);

    auto host = TestHost {};
    auto session = Session::create(SessionOptions {}, host);
    REQUIRE(session.has_value());
    auto compiling = Session::create(SessionOptions { .engine = EngineKind::Compiled }, host);
    CHECK(session->engine() == (compiling ? EngineKind::Compiled : EngineKind::Interpreter));
    CHECK(text(session->run(script("(call $hello)"))) == "completed");
}

TEST_CASE("Session.can_be_moved")
{
    auto host = TestHost {};
    auto first = createOrSkip(eachEngine(), host);
    REQUIRE(
        text(first.run(compiled(R"((func (export "main")) (export "f" (func $hello)))", { .name = "lib" })))
        == "completed");
    auto second = std::move(first);
    CHECK(text(second.run(compiled(R"((func (export "main") (call $f)))",
                                   { .imports = R"((import "lib" "f" (func $f)))" })))
          == "completed");
    CHECK(host.output == "hello\n");
}
