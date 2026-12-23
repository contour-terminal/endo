// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <runtime/EngineConfig.hpp>
#include <runtime/RuntimeModule.hpp>
#include <runtime/SharedRuntime.hpp>
#include <runtime/TestEngine.hpp>

namespace api = isoline::api;

using endo::runtime::EndingKind;
using endo::runtime::InterruptAnswer;
using endo::runtime::InterruptPhase;

namespace
{

constexpr auto I32 = api::ValueType { .kind = api::ValueKind::I32 };

/// Programs as the code generator would write them. Each exported function without parameters is one.
///
/// `$guarded` is what a body with cleanup becomes, with body and cleanup as functions for brevity.
constexpr auto GuestModule = std::string_view { R"(
(module
  (type $program (func))
  (type $cleanup (func (result i32)))
  (import "host" "print" (func $print (param i32)))
  (import "runtime" "failure" (tag $failure (param i32 i32)))
  (import "runtime" "exit" (tag $exit (param i32)))
  (import "runtime" "cancelled" (tag $cancelled))
  (import "runtime" "countdown" (global $countdown (mut i32)))
  (import "runtime" "check" (func $check))
  (import "runtime" "begin_cleanup" (func $begin_cleanup))
  (import "runtime" "begin_unwinding_cleanup" (func $begin_unwinding_cleanup))
  (import "runtime" "end_cleanup" (func $end_cleanup))
  (import "runtime" "cleaned" (func $cleaned))
  (import "runtime" "enter" (func $enter (param (ref $program)) (result i32 i32 i32)))
  (tag $foreign)
  (elem declare func $returns $fails $spins $guarded_spins $returns_slowly_cleaned
    $quiet_cleanup $slow_cleanup $error_cleanup $failing_cleanup $entering_cleanup $late_failing_cleanup
    $nested_failing_cleanup $entering_failing_cleanup $returns_cleanup_fails_late
    $returns_nested_cleanup_fails $returns_entering_cleanup_fails)

  ;; Runs $body, then $cleanup, which returns an error value, or 0 for none. Prints 100 for a cleanup that
  ;; threw while another exception was under way.
  (func $guarded (param $body (ref $program)) (param $cleanup (ref $cleanup))
    (local $error i32) (local $exception exnref)
    (block $unwinding (result exnref)
      (try_table (catch_all_ref $unwinding) (call_ref $program (local.get $body)))
      (call $begin_cleanup)
      (block $cleanup_threw (result exnref)
        (local.set $error
          (try_table (result i32) (catch_all_ref $cleanup_threw) (call_ref $cleanup (local.get $cleanup))))
        (if (local.get $error) (then (call $print (local.get $error))))
        (call $end_cleanup)
        (call $cleaned)
        (return))
      (call $end_cleanup)
      (throw_ref))
    (local.set $exception)
    (call $begin_unwinding_cleanup)
    (block $done
      (block $threw
        (local.set $error
          (try_table (result i32) (catch_all $threw) (call_ref $cleanup (local.get $cleanup))))
        (if (local.get $error) (then (call $print (local.get $error))))
        (br $done))
      (call $print (i32.const 100)))
    (call $end_cleanup)
    (throw_ref (local.get $exception)))

  ;; Makes $count iterations, or runs for ever if it is 0.
  (func $loop (param $count i32) (local $left i32)
    (local.set $left (global.get $countdown))
    (loop $next
      (local.set $left (i32.sub (local.get $left) (i32.const 1)))
      (if (i32.eqz (local.get $left))
        (then (call $check) (local.set $left (global.get $countdown))))
      (local.set $count (i32.sub (local.get $count) (i32.const 1)))
      (br_if $next (local.get $count)))
    (global.set $countdown (local.get $left)))

  ;; ---- Cleanups. Those that print do so first.
  (func $quiet_cleanup (result i32) (i32.const 0))
  ;; Asks twice on its way if it starts with a full countdown, and prints 2 at its end.
  (func $slow_cleanup (result i32)
    (call $print (i32.const 1)) (call $loop (i32.const 2048)) (call $print (i32.const 2)) (i32.const 0))
  (func $error_cleanup (result i32) (call $print (i32.const 3)) (i32.const 50))
  (func $failing_cleanup (result i32)
    (call $print (i32.const 4)) (throw $failure (i32.const 8) (i32.const 9)))
  ;; Enters another program, as a host function that calls back does, and prints how it ended.
  (func $entering_cleanup (result i32)
    (drop (call $slow_cleanup))
    (call $enter (ref.func $returns)) (drop) (drop) (call $print)
    (i32.const 0))
  ;; Asks twice before it fails.
  (func $late_failing_cleanup (result i32)
    (drop (call $slow_cleanup)) (call $failing_cleanup))
  ;; Fails after a body of its own ended normally and was cleaned up.
  (func $nested_failing_cleanup (result i32)
    (call $guarded (ref.func $returns) (ref.func $quiet_cleanup)) (call $failing_cleanup))
  ;; Fails after a program it entered ended normally.
  (func $entering_failing_cleanup (result i32)
    (call $enter (ref.func $returns)) (drop) (drop) (drop) (call $failing_cleanup))

  ;; ---- Programs
  (func $returns (export "returns"))
  (func $fails (export "fails") (throw $failure (i32.const 5) (i32.const 7)))
  (func (export "exits") (throw $exit (i32.const 3)))
  (func (export "throws_foreign") (throw $foreign))
  (func $spins (export "spins") (call $loop (i32.const 0)))

  (func $guarded_spins (export "guarded_spins")
    (call $guarded (ref.func $spins) (ref.func $slow_cleanup)))
  (func (export "guarded_twice_spins")
    (call $guarded (ref.func $guarded_spins) (ref.func $quiet_cleanup)))
  (func (export "fails_slowly_cleaned")
    (call $guarded (ref.func $fails) (ref.func $slow_cleanup)))
  (func $returns_slowly_cleaned (export "returns_slowly_cleaned")
    (call $guarded (ref.func $returns) (ref.func $slow_cleanup)))
  (func (export "returns_slowly_cleaned_twice")
    (call $guarded (ref.func $returns_slowly_cleaned) (ref.func $slow_cleanup)))
  (func (export "returns_entering_cleanup")
    (call $guarded (ref.func $returns) (ref.func $entering_cleanup)))

  (func (export "fails_cleanup_returns_error")
    (call $guarded (ref.func $fails) (ref.func $error_cleanup)))
  (func (export "fails_cleanup_fails")
    (call $guarded (ref.func $fails) (ref.func $failing_cleanup)))
  (func (export "returns_cleanup_returns_error")
    (call $guarded (ref.func $returns) (ref.func $error_cleanup)))
  (func (export "returns_cleanup_fails")
    (call $guarded (ref.func $returns) (ref.func $failing_cleanup)))
  (func (export "spins_cleanup_fails")
    (call $guarded (ref.func $spins) (ref.func $failing_cleanup)))

  (func (export "returns_cleaned_then_fails")
    (call $guarded (ref.func $returns) (ref.func $quiet_cleanup))
    (call $guarded (ref.func $fails) (ref.func $quiet_cleanup)))
  (func $returns_cleanup_fails_late
    (call $guarded (ref.func $returns) (ref.func $late_failing_cleanup)))
  (func (export "returns_cleanup_fails_late_cleaned")
    (call $guarded (ref.func $returns_cleanup_fails_late) (ref.func $quiet_cleanup)))
  (func $returns_nested_cleanup_fails
    (call $guarded (ref.func $returns) (ref.func $nested_failing_cleanup)))
  (func (export "returns_nested_cleanup_fails_cleaned")
    (call $guarded (ref.func $returns_nested_cleanup_fails) (ref.func $quiet_cleanup)))
  (func $returns_entering_cleanup_fails
    (call $guarded (ref.func $returns) (ref.func $entering_failing_cleanup)))
  (func (export "returns_entering_cleanup_fails_cleaned")
    (call $guarded (ref.func $returns_entering_cleanup_fails) (ref.func $quiet_cleanup)))
)
)" };

/// What `enter` returned.
struct Ending
{
    EndingKind kind = EndingKind::Returned; ///< How the program ended.
    int32_t first = 0;                      ///< The first value.
    int32_t second = 0;                     ///< The second value.

    bool operator==(Ending const&) const = default;

    /// Writes @p ending into the message of a failed check.
    friend std::ostream& operator<<(std::ostream& out, Ending const& ending)
    {
        return out << "ending " << int32_t { std::to_underlying(ending.kind) } << " with " << ending.first
                   << ", " << ending.second;
    }
};

/// The host's side: gives the answers a test prepared, then GoOn, and notes what the program does.
struct ScriptedHost
{
    /// Ends a program that does not stop when it should have.
    static constexpr auto MostQuestions = std::size_t { 100 };

    std::vector<InterruptAnswer> answers; ///< The answers, in order.
    std::vector<InterruptPhase> phases;   ///< The phase of each question so far.
    std::vector<int32_t> printed;         ///< What the program printed.

    /// Answers a question asked in @p phase.
    InterruptAnswer poll(InterruptPhase phase)
    {
        phases.push_back(phase);
        if (phases.size() > MostQuestions)
            return InterruptAnswer::Abandon;
        return phases.size() <= answers.size() ? answers[phases.size() - 1] : InterruptAnswer::GoOn;
    }
};

/// The runtime module and GuestModule in one store.
class RuntimeGuest
{
  public:
    /// Loads and links both modules; skips the test where @p engine cannot run on this machine.
    /// @param engine The kind of engine.
    explicit RuntimeGuest(api::ExecutionEngine engine): _engine { endo::runtime::testing::configFor(engine) }
    {
        auto const runtime = endo::runtime::testing::runtimeOrSkip(engine);
        auto const text = isoline::text::compileText(GuestModule, isoline::text::TextLimits {});
        REQUIRE(text.has_value());
        auto const guest = endo::runtime::testing::loadOrSkip(_engine, *text);

        REQUIRE(_engine.prepareThread().has_value());
        // The main thread of a Windows program has a stack of 1 MiB, too small for the default depth
        // of nested calls.
        auto options = api::StoreOptions {};
        options.stackFit = api::StackFit::FitToThisThread;
        auto store = api::Store::create(_engine, _allocator, options);
        REQUIRE(store.has_value());
        _store = std::move(*store);

        auto imports = api::Imports {};
        endo::runtime::testing::defineUnexpected(imports, { "poll" });
        imports.define("host",
                       "poll",
                       api::FuncType { .params = { I32 }, .results = { I32 } },
                       api::makeTypedHostFunction<int32_t(int32_t)>([this](int32_t phase) noexcept {
                           return std::to_underlying(host.poll(static_cast<InterruptPhase>(phase)));
                       }));
        imports.define("host",
                       "print",
                       api::FuncType { .params = { I32 }, .results = {} },
                       api::makeTypedHostFunction<void(int32_t)>(
                           [this](int32_t value) noexcept { host.printed.push_back(value); }));
        auto runtimeInstance = _store->instantiate(runtime, imports);
        REQUIRE(runtimeInstance.has_value());
        _runtime.emplace(std::move(*runtimeInstance));

        for (auto const& exported: runtime.exports())
            imports.define("runtime", std::string { exported.name }, *_runtime, exported.name);
        auto guestInstance = _store->instantiate(guest, imports);
        REQUIRE(guestInstance.has_value());
        _guest.emplace(std::move(*guestInstance));
    }

    RuntimeGuest(RuntimeGuest const&) = delete;
    RuntimeGuest& operator=(RuntimeGuest const&) = delete;
    RuntimeGuest(RuntimeGuest&&) = delete;
    RuntimeGuest& operator=(RuntimeGuest&&) = delete;
    ~RuntimeGuest() = default;

    /// Runs the program @p name through `enter`.
    /// @param name What GuestModule exports it as.
    /// @param answers What the host answers when asked for Ctrl-C.
    /// @return How it ended; nothing if by the trap `unreachable`. Any other way fails the test.
    [[nodiscard]] std::optional<Ending> run(std::string_view name, std::vector<InterruptAnswer> answers = {})
    {
        host = ScriptedHost { .answers = std::move(answers), .phases = {}, .printed = {} };
        auto const program = _guest->function(name);
        REQUIRE(program.has_value());
        auto const reference = api::Ref { .kind = api::RefKind::Func, .address = program->address() };
        auto const enter = _runtime->typed<std::tuple<int32_t, int32_t, int32_t>(api::Ref)>("enter");
        REQUIRE(enter.has_value());

        auto const result = enter->call(*_store, reference);
        if (result)
            return Ending {
                .kind = static_cast<EndingKind>(std::get<0>(*result)),
                .first = std::get<1>(*result),
                .second = std::get<2>(*result),
            };
        auto const* const trap = std::get_if<api::Trap>(&result.error().detail);
        REQUIRE(trap != nullptr);
        REQUIRE(trap->code == api::TrapCode::Unreachable);
        return std::nullopt;
    }

    /// Makes the runtime module usable again after a trap.
    void recover()
    {
        auto const function = _runtime->typed<void()>("recover");
        REQUIRE(function.has_value());
        REQUIRE(function->call(*_store).has_value());
    }

    /// The loop iterations left until the next question.
    [[nodiscard]] uint32_t countdown()
    {
        auto const value = _store->globalValue(_runtime->global("countdown").value());
        REQUIRE(value.has_value());
        return std::get<api::I32>(*value).bits;
    }

    /// Sets the loop iterations left until the next question to @p left.
    void setCountdown(uint32_t left)
    {
        REQUIRE(_store->setGlobal(_runtime->global("countdown").value(), api::I32 { left }).has_value());
    }

    ScriptedHost host; ///< The host's side, as the last run left it.

  private:
    api::Engine _engine;
    api::HeapMemoryAllocator _allocator;
    std::unique_ptr<api::Store> _store;
    std::optional<api::Instance> _runtime;
    std::optional<api::Instance> _guest;
};

/// Runs the rest of the test once on each engine.
/// @return The kind of engine.
api::ExecutionEngine eachEngine()
{
    return GENERATE(api::ExecutionEngine::Interpreter, api::ExecutionEngine::Compiled);
}

/// Skips the test in a build that is meant to have no compiled code. Fails it if the code is missing for any
/// other reason.
void requireEmbeddedCode()
{
    using endo::runtime::Precompilation;
    auto const made = endo::runtime::precompilation();
    if (made == Precompilation::CrossCompiled)
        SKIP("a cross-compiled build has no such code");
    if (made == Precompilation::BuildCpuLacksFeatures)
        SKIP("the machine that built this lacks features that the code needs");
    REQUIRE(made == Precompilation::Done);
    REQUIRE_FALSE(endo::runtime::precompiledRuntimeModule().empty());
}

using enum InterruptAnswer;
using Phases = std::vector<InterruptPhase>;
using Printed = std::vector<int32_t>;

constexpr auto Running = InterruptPhase::Running;
constexpr auto UnwindingStart = InterruptPhase::UnwindingStart;
constexpr auto Cleanup = InterruptPhase::Cleanup;

constexpr auto Cancelled = Ending { .kind = EndingKind::Cancelled };
/// How the programs named `fails…` end.
constexpr auto Failed = Ending { .kind = EndingKind::Failure, .first = 5, .second = 7 };

} // namespace

TEST_CASE("RuntimeModule.the_code_in_endo_is_used")
{
    requireEmbeddedCode();
    std::ignore = endo::runtime::testing::runtimeOrSkip(api::ExecutionEngine::Compiled);
    auto const lacking = endo::runtime::FixedCpuFeatures.without(api::HostCpuFeatureProbe {}.features());
    if (lacking != isoline::compiler::machine::CpuFeatures {})
        SKIP("this machine lacks features that the code needs");
    CHECK(endo::runtime::sharedRuntime(api::ExecutionEngine::Compiled).code
          == endo::runtime::RuntimeCode::Embedded);
}

TEST_CASE("RuntimeModule.the_code_in_endo_is_refused_with_other_cpu_features")
{
    // What happens on a machine that lacks some of the fixed features. Here it has more of them.
    requireEmbeddedCode();
    auto const code = endo::runtime::precompiledRuntimeModule();
    auto config = endo::runtime::testing::configFor(api::ExecutionEngine::Compiled);
    config.cpuFeatures = api::HostCpuFeatureProbe {}.features();
    auto const engine = api::Engine { config };
    if (engine.identity() == endo::runtime::sharedRuntime(api::ExecutionEngine::Compiled).engine.identity())
        SKIP("this machine has no other features");
    auto const object = isoline::cache::acceptFromTrustedChannel({ code.begin(), code.end() }, {});
    REQUIRE(object.has_value());
    CHECK_FALSE(engine.loadPrecompiled(*object, {}).has_value());
    CHECK(engine.load(endo::runtime::runtimeModule()).has_value());
}

TEST_CASE("RuntimeModule.loads")
{
    auto const module = endo::runtime::testing::runtimeOrSkip(eachEngine());

    /// The type of the export @p name, if it is of the kind @p Type; else null.
    auto const typeOf = [&]<typename Type>(std::string_view name, std::type_identity<Type>) {
        auto const found = std::ranges::find(module.exports(), name, &api::ExportDescription::name);
        return found != module.exports().end() ? std::get_if<Type>(&found->type) : nullptr;
    };
    auto const isTag = [&](std::string_view name, std::vector<api::ValueType> const& params) {
        auto const* const tag = typeOf(name, std::type_identity<api::TagType> {});
        return tag != nullptr && *tag->type == api::FuncType { .params = params, .results = {} };
    };

    CHECK(isTag("failure", { I32, I32 }));
    CHECK(isTag("exit", { I32 }));
    CHECK(isTag("cancelled", {}));

    auto const* const enter = typeOf("enter", std::type_identity<api::FuncType const*> {});
    REQUIRE(enter != nullptr);
    CHECK((*enter)->results == std::vector { I32, I32, I32 });
    REQUIRE((*enter)->params.size() == 1);
    auto const program = (*enter)->params.front();
    CHECK(program.kind == api::ValueKind::Ref);
    CHECK(program.nullable == isoline::binary::Nullable::No);
    REQUIRE(program.heap.kind == isoline::binary::AbstractHeapType::Concrete);
    auto const* const programType =
        std::get_if<api::FuncType>(&module.types()[program.heap.typeIndex].composite);
    REQUIRE(programType != nullptr);
    CHECK(*programType == api::FuncType {});

    for (auto const* const name:
         { "check", "begin_cleanup", "begin_unwinding_cleanup", "end_cleanup", "cleaned", "recover" })
    {
        INFO(name);
        auto const* const function = typeOf(name, std::type_identity<api::FuncType const*> {});
        REQUIRE(function != nullptr);
        CHECK(**function == api::FuncType {});
    }

    auto const* const countdown = typeOf("countdown", std::type_identity<api::GlobalType const*> {});
    REQUIRE(countdown != nullptr);
    CHECK(**countdown == api::GlobalType { .type = I32, .mutability = api::Mutability::Var });

    for (auto const& import: module.imports())
        CHECK(import.module == "host");
    auto const imports = module.imports();
    auto const found = std::ranges::find(imports, "poll", &api::ImportDescription::name);
    REQUIRE(found != imports.end());
    auto const& poll = *found;
    auto const* const pollType = std::get_if<api::FuncType const*>(&poll.type);
    REQUIRE(pollType != nullptr);
    CHECK(**pollType == api::FuncType { .params = { I32 }, .results = { I32 } });
}

TEST_CASE("RuntimeModule.enter_says_how_a_program_ended")
{
    auto guest = RuntimeGuest { eachEngine() };
    CHECK(guest.run("returns") == Ending {});
    CHECK(guest.run("fails") == Failed);
    CHECK(guest.run("exits") == Ending { .kind = EndingKind::Exit, .first = 3 });
    CHECK(guest.run("spins", { GoOn, Cancel }) == Cancelled);
    CHECK(guest.host.phases == Phases { Running, Running });
    CHECK(guest.run("throws_foreign") == Ending { .kind = EndingKind::Foreign });
}

// Rule 4 for stopping: the first cleanup asks at its start, in a phase of its own.
TEST_CASE("RuntimeModule.the_first_unwinding_cleanup_asks_at_its_start")
{
    auto guest = RuntimeGuest { eachEngine() };

    SECTION("after Ctrl-C, and the cleanup has a full countdown from there")
    {
        CHECK(guest.run("guarded_spins", { Cancel }) == Cancelled);
        CHECK(guest.host.phases == Phases { Running, UnwindingStart, Cleanup, Cleanup });
        CHECK(guest.host.printed == Printed { 1, 2 });
    }
    SECTION("after a failure")
    {
        CHECK(guest.run("fails_slowly_cleaned") == Failed);
        CHECK(guest.host.phases == Phases { UnwindingStart, Cleanup, Cleanup });
    }
    SECTION("but the next one asks as a running cleanup, since a press may be meant for the first")
    {
        CHECK(guest.run("guarded_twice_spins", { Cancel }) == Cancelled);
        CHECK(guest.host.phases == Phases { Running, UnwindingStart, Cleanup, Cleanup, Cleanup });
    }
    SECTION("in every program anew")
    {
        CHECK(guest.run("fails_slowly_cleaned") == Failed);
        CHECK(guest.run("fails_slowly_cleaned") == Failed);
        CHECK(guest.host.phases == Phases { UnwindingStart, Cleanup, Cleanup });
    }
    SECTION("also when a body before it ended normally and was cleaned up")
    {
        CHECK(guest.run("returns_cleaned_then_fails") == Failed);
        CHECK(guest.host.phases == Phases { UnwindingStart });
    }
}

TEST_CASE("RuntimeModule.a_press_during_cleanup")
{
    auto guest = RuntimeGuest { eachEngine() };

    SECTION("cancels a program that had ended normally, after its cleanup")
    {
        CHECK(guest.run("returns_slowly_cleaned", { StopAfterCleanup }) == Cancelled);
        CHECK(guest.host.phases == Phases { Cleanup, Cleanup });
        CHECK(guest.host.printed == Printed { 1, 2 });
    }
    SECTION("does not make the next cleanup forget a press: the user was warned already")
    {
        CHECK(guest.run("returns_slowly_cleaned_twice", { StopAfterCleanup }) == Cancelled);
        CHECK(guest.host.phases == Phases { Cleanup, Cleanup, Cleanup, Cleanup, Cleanup });
        CHECK(guest.host.printed == Printed { 1, 2, 1, 2 });
    }
    SECTION("is not forgotten by the next cleanup if this one fails after a normal end")
    {
        auto const cleanupFailed = Ending { .kind = EndingKind::Failure, .first = 8, .second = 9 };
        CHECK(guest.run("returns_cleanup_fails_late_cleaned", { StopAfterCleanup }) == cleanupFailed);
        CHECK(guest.host.phases == Phases { Cleanup, Cleanup, Cleanup });
        CHECK(guest.run("returns_nested_cleanup_fails_cleaned") == cleanupFailed);
        CHECK(guest.host.phases == Phases { Cleanup });
        CHECK(guest.run("returns_entering_cleanup_fails_cleaned") == cleanupFailed);
        CHECK(guest.host.phases == Phases { Cleanup });
    }
    SECTION("does not replace a failure, and does not stop the next program")
    {
        CHECK(guest.run("fails_slowly_cleaned", { GoOn, StopAfterCleanup }) == Failed);
        CHECK(guest.host.printed == Printed { 1, 2 });
        CHECK(guest.run("returns_slowly_cleaned") == Ending {});
    }
    SECTION("is not lost when the cleanup enters another program")
    {
        CHECK(guest.run("returns_entering_cleanup", { StopAfterCleanup }) == Cancelled);
        CHECK(guest.host.printed == Printed { 1, 2, std::to_underlying(EndingKind::Returned) });
    }
    SECTION("abandons the cleanup if the host says so, and the module recovers")
    {
        CHECK(guest.run("guarded_twice_spins", { Cancel, GoOn, StopAfterCleanup, Abandon }) == std::nullopt);
        CHECK(guest.host.printed == Printed { 1 });
        guest.recover();
        CHECK(guest.run("returns_slowly_cleaned") == Ending {});
        CHECK(guest.host.phases == Phases { Cleanup, Cleanup });
        CHECK(guest.run("guarded_spins", { Cancel }) == Cancelled);
        CHECK(guest.host.phases == Phases { Running, UnwindingStart, Cleanup, Cleanup });
    }
}

TEST_CASE("RuntimeModule.every_question_starts_a_full_countdown")
{
    auto guest = RuntimeGuest { eachEngine() };
    auto const full = guest.countdown();
    CHECK(full == 1024);

    // Asked at the start of the cleanup, whose 2,048 iterations then ask twice.
    guest.setCountdown(5);
    CHECK(guest.run("fails_slowly_cleaned") == Failed);
    CHECK(guest.host.phases == Phases { UnwindingStart, Cleanup, Cleanup });
    CHECK(guest.countdown() == full);

    guest.setCountdown(5);
    guest.recover();
    CHECK(guest.countdown() == full);
}

// Rule 5 for stopping.
TEST_CASE("RuntimeModule.a_failing_cleanup_never_replaces_what_is_under_way")
{
    auto guest = RuntimeGuest { eachEngine() };

    CHECK(guest.run("fails_cleanup_returns_error") == Failed);
    CHECK(guest.host.printed == Printed { 3, 50 });
    CHECK(guest.run("fails_cleanup_fails") == Failed);
    CHECK(guest.host.printed == Printed { 4, 100 });
    CHECK(guest.run("spins_cleanup_fails", { Cancel }) == Cancelled);
    CHECK(guest.host.printed == Printed { 4, 100 });

    // Nothing is under way: an error value is printed, a failure goes on.
    CHECK(guest.run("returns_cleanup_returns_error") == Ending {});
    CHECK(guest.host.printed == Printed { 3, 50 });
    CHECK(guest.run("returns_cleanup_fails")
          == Ending { .kind = EndingKind::Failure, .first = 8, .second = 9 });
}

TEST_CASE("RuntimeModule.an_answer_the_phase_does_not_allow_traps")
{
    auto guest = RuntimeGuest { eachEngine() };
    CHECK(guest.run("spins", { StopAfterCleanup }) == std::nullopt);
    guest.recover();
    CHECK(guest.run("guarded_spins", { Cancel, StopAfterCleanup }) == std::nullopt);
    guest.recover();
    CHECK(guest.run("guarded_spins", { Cancel, GoOn, Cancel }) == std::nullopt);
    guest.recover();
    CHECK(guest.run("spins", { static_cast<InterruptAnswer>(4) }) == std::nullopt);
}
