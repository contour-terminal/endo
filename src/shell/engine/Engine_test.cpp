// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/Engine.hpp>
#include <shell/engine/TestSurroundings.hpp>

#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <codegen/Compiler.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Checker.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/prompt/PromptCheck.hpp>
#include <frontend/prompt/PromptScope.hpp>
#include <frontend/prompt/PromptTypes.hpp>
#include <frontend/prompt/TestPrompt.hpp>
#include <frontend/syntax/PromptLine.hpp>
#include <frontend/syntax/TestHereDocuments.hpp>
#include <runtime/Interrupts.hpp>
#include <runtime/Session.hpp>
#include <runtime/ShellProperties.hpp>
#include <typedtree/Text.hpp>
#include <typedtree/Tree.hpp>

using namespace endo::engine;
using namespace endo::engine::testing;
using endo::frontend::Layer;
using endo::typedtree::Tree;
using Kind = Outcome::Kind;

namespace
{

/// An engine and its surroundings.
struct Prompt
{
    /// @param memory Where its lines keep their values.
    explicit Prompt(endo::codegen::ValueMemory memory = endo::codegen::ValueMemory::Collected):
        engine { create(around, memory) }
    {
    }

    static Engine create(TestSurroundings& around, endo::codegen::ValueMemory memory)
    {
        auto parts = around.get();
        parts.memory = memory;
        return Engine::create(parts).value();
    }

    TestSurroundings around;
    Engine engine;

    /// Runs a tree and says how that ended: kind, exit code and message.
    std::string run(Tree const& tree, std::span<Tree const> modules = {}, Layer layer = Layer::Prompt)
    {
        last = engine.run(tree, modules, layer);
        return std::format("{} {} {}", nameOf(last.kind), last.exitCode, last.message);
    }

    /// The numbers of the definitions that count after the last run, or that it could not run.
    [[nodiscard]] std::string counted() const
    {
        if (!last.counted)
            return "could not run";
        auto text = std::string {};
        for (auto const id: *last.counted)
            text += std::format("{} ", std::to_underlying(id));
        return text;
    }

    Outcome last;
};

/// @param line A typed line of one part.
/// @return Its tree, as the prompt makes it.
Tree treeOfLine(std::string const& line)
{
    auto const& catalogue = endo::frontend::Catalogue::builtIn();
    auto scope = endo::frontend::PromptScope { catalogue };
    auto diagnostics = endo::frontend::Diagnostics { "" };
    auto parsed = endo::frontend::syntax::parseLine(line, scope, diagnostics);
    REQUIRE_FALSE(diagnostics.hasErrors());
    REQUIRE(parsed.parts.size() == 1);
    auto& part = parsed.parts.front();
    auto const session =
        endo::frontend::SessionPart { .session = "session:1", .role = part.role, .deciding = part.deciding };
    auto checked = endo::frontend::checkPart(std::move(part.file), line, session, scope, catalogue, {});
    REQUIRE(checked.tree.has_value());
    return *std::move(checked.tree);
}

/// The layer of a directory config.
constexpr auto Config = Layer { 1 };

/// A statement that sets a function for `Prompt.indicator`.
/// @param text What the function returns.
/// @param before What it does before that.
std::string settingIndicator(std::string_view text, std::string_view before)
{
    return std::format(
        R"((callDirect (builtin "Prompt.setFunction") 0 @1:1-1:9 (typeArgs) (string "Prompt.indicator" 2 @1:1-1:9)
  (lambda 20 @1:1-1:9 (params (0 "" 0)) (captures) (notChecked)
    (block 2 @1:1-1:9 (cleanup) {} (string "{}" 2 @1:1-1:9)))))",
        before,
        text);
}

/// Has one property. Setting it removes all functions, as a preset of the prompt does.
class PresetOnly final: public endo::runtime::ShellProperties
{
  public:
    [[nodiscard]] endo::runtime::PropertyChange set(
        std::string_view /*name*/, endo::runtime::PropertyValue const& /*value*/) noexcept override
    {
        return endo::runtime::PropertyChange::MadeWithoutFunctions;
    }

    [[nodiscard]] std::optional<endo::runtime::PropertyValue> get(std::string_view /*name*/) noexcept override
    {
        return std::nullopt;
    }
};

} // namespace

TEST_CASE("Engine.library_modules")
{
    auto prompt = Prompt {};
    auto const& files = core::platform::NativeFileSystem::instance();
    auto modules = endo::frontend::FileModuleSource { files, {} };
    auto checker = endo::frontend::Checker { endo::frontend::Catalogue::builtIn(), modules };
    auto const results = checker.check("uses console\nprintln (distinct [1; 1; 2])", "init.endo");
    REQUIRE(results.front().tree != nullptr);
    auto const text = endo::typedtree::toText(*results.front().tree);
    constexpr auto Name = std::string_view { "session:file" };
    REQUIRE(text.contains(Name));
    // The second time, the module is loaded already.
    for (auto const* const name: { "session:1", "session:2" })
    {
        auto renamed = text;
        renamed.replace(renamed.find(Name), Name.size(), name);
        CHECK(prompt.run(treeOf(renamed)) == "completed 0 ");
        CHECK(prompt.around.output.take() == "[1; 2]\n");
    }
}

TEST_CASE("Engine.here_document_of_a_typed_line")
{
    if (endo::frontend::testing::hasNoHereDocuments())
        return;
    auto prompt = Prompt {};
    REQUIRE(prompt.around.system.variables.set("NAME", "world"));
    CHECK(prompt.run(treeOfLine("cat <<EOF\nhello $NAME\nEOF")) == "completed 0 ");
    CHECK(prompt.around.output.take() == "hello world\n");
}

TEST_CASE("Engine.contracts_are_checked")
{
    // The lines, and what the last one does.
    using Sample = std::pair<std::vector<std::string_view>, std::string_view>;
    auto const samples = std::to_array<Sample>({
        { { "let half (n: i64): i64\n    requires n > 0\n  = n / 2", "println (half 8)" },
          "completed 0 4\n" },
        { { "let half (n: i64): i64\n    requires n > 0\n  = n / 2", "println (half 0)" },
          "check failed 1 check failed: the condition of a 'requires' does not hold" },
        { { "let next (n: i64): i64\n    ensures result > 0\n  = n + 1", "println (next 0)" },
          "completed 0 1\n" },
        { { "let next (n: i64): i64\n    ensures result > 0\n  = n + 1", "println (next -1)" },
          "check failed 1 check failed: the condition of an 'ensures' does not hold" },
        // It is also about what leaves the function early.
        { { "let next (n: option<i64>): option<i64>\n    ensures result != None\n  = Some (n? + 1)",
            "println (next (Some 1))" },
          "completed 0 Some 2\n" },
        { { "let next (n: option<i64>): option<i64>\n    ensures result != None\n  = Some (n? + 1)",
            "println (next None)" },
          "check failed 1 check failed: the condition of an 'ensures' does not hold" },
        { { "let same (n: i64) (m: i64): (i64 where self > n) = m", "println (same 1 2)" },
          "completed 0 2\n" },
        { { "let same (n: i64) (m: i64): (i64 where self > n) = m", "println (same 2 1)" },
          "check failed 1 check failed: the condition of an 'ensures' does not hold" },
        { { "type Port = i64 where self > 0", "println (Port 0)" },
          "check failed 1 check failed: the condition of the type does not hold" },
        { { "type Port = i64 where self > 0", "println (tryPort 0, tryPort 1)" },
          "completed 0 (None, Some 1)\n" },
        // A function in front of a type can take a value of it, and the condition can call that function.
        { { "module M =\n    let isGood (p: Port): bool = 100 / p != 7\n    type Port = i64 where isGood "
            "self",
            "println (M.tryPort 5)" },
          "completed 0 Some 5\n" },
        { { "module M =\n    let isGood (p: Port): bool = 100 / p != 7\n    type Port = i64 where isGood "
            "self",
            "println (M.tryPort 0)" },
          "check failed 1 check failed: division by zero" },
        { { "let f (n: i64) =\n    let x: (i64 where self > 0) = n\n    println x", "f 1" },
          "completed 0 1\n" },
        { { "let f (n: i64) =\n    let x: (i64 where self > 0) = n\n    println x", "f 0" },
          "check failed 1 check failed: the condition of an 'ensures' does not hold" },
        { { "type R = { d: i64 where self > 0; e: i64 }", "println { d = 1; e = 0 }" },
          "completed 0 { d = 1; e = 0 }\n" },
        { { "type R = { d: i64 where self > 0; e: i64 }", "println { d = 0; e = 0 }" },
          "check failed 1 check failed: the condition of the type does not hold" },
        { { "type R = { d: i64 where self > 0; e: i64 }",
            "let r = { d = 1; e = 0 }",
            "println { r with d = 0 }" },
          "check failed 1 check failed: the condition of the type does not hold" },
        { { "type S = | A of i64 * (i64 where self > 0) | B", "println [A (0, 1); B]" },
          "completed 0 [A (0, 1); B]\n" },
        { { "type S = | A of i64 * (i64 where self > 0) | B", "println (A (1, 0))" },
          "check failed 1 check failed: the condition of the type does not hold" },
        // The names of the parameters stand for the parts of a tuple.
        { { "let first ((a, b): (i64, i64)): i64\n    requires a < b\n  = a", "println (first (1, 2))" },
          "completed 0 1\n" },
        { { "let first ((a, b): (i64, i64)): i64\n    requires a < b\n  = a", "println (first (2, 1))" },
          "check failed 1 check failed: the condition of a 'requires' does not hold" },
        // Numbers in conditions have no limits, and can have different types.
        { { "let same (n: i64) (small: u8): i64\n    requires n + 1 > n && n >= small\n  = n",
            "println (same 9223372036854775807 255)" },
          "completed 0 9223372036854775807\n" },
        { { "let f (n: i64) =\n    assert n > 0\n    println n", "f 1" }, "completed 0 1\n" },
        { { "let f (n: i64) =\n    assert n > 0\n    println n", "f 0" },
          "check failed 1 check failed: an 'assert' does not hold" },
        { { "let f (n: i64) =\n    assume n > 0 because \"so\"\n    println n", "f 0" },
          "check failed 1 check failed: what an 'assume' says does not hold" },
        // An `invariant` holds in front of each round of a `while` and behind the last one.
        { { "let f (last: i64) =\n    let mut n = 0\n    while n < 3 do\n        invariant n <= last\n"
            "        n <- n + 1\n    println n",
            "f 3" },
          "completed 0 3\n" },
        { { "let f (last: i64) =\n    let mut n = 0\n    while n < 3 do\n        invariant n <= last\n"
            "        n <- n + 1\n    println n",
            "f 2" },
          "check failed 1 check failed: an 'invariant' does not hold" },
        // That of a `for` can name the element. Then it is not looked at behind the last round.
        { { "let f (last: i64) =\n    let mut n = 0\n    for i in 1 .. 3 do\n        invariant n <= last && "
            "n < i\n"
            "        n <- n + 1\n    println n",
            "f 2" },
          "completed 0 3\n" },
        { { "let f (last: i64) =\n    let mut n = 0\n    for i in 1 .. 3 do\n        invariant n <= last && "
            "n < i\n"
            "        n <- n + 1\n    println n",
            "f 1" },
          "check failed 1 check failed: an 'invariant' does not hold" },
        { { "let f (last: i64) =\n    let mut n = 0\n    for i in 1 .. 3 do\n        invariant n <= last\n"
            "        n <- n + 1\n    println n",
            "f 2" },
          "check failed 1 check failed: an 'invariant' does not hold" },
        // The condition in the type of a variable also holds for what a later line assigns.
        { { "let mut n: (i64 where self > 0) = 5", "n <- 7", "println n" }, "completed 0 7\n" },
        { { "let mut n: (i64 where self > 0) = 5", "n <- 0" },
          "check failed 1 check failed: the condition of the type does not hold" },
        { { "let mut n: (i64 where self > 0) = 5", "let change (to: i64) = n <- to", "change 0" },
          "check failed 1 check failed: the condition of the type does not hold" },
        { { "let mut xs: list<(i64 where self > 0)> = [1]", "xs <- [1; 0]" },
          "check failed 1 check failed: the condition of the type does not hold" },
        { { "type Below<'n: i64> = i64 where self < 'n", "let mut b: Below<3> = Below 2", "b <- Below 3" },
          "check failed 1 check failed: the condition of the type does not hold" },
        { { "module M =\n    let mut n: (i64 where self > 0) = 5", "M.n <- 0" },
          "check failed 1 check failed: the condition of the type does not hold" },
        // A type of an earlier line that depends on values
        { { "type Below<'n: i64> = i64 where self < 'n", "let f (b: Below<3>): i64 = i64 b", "f (Below 3)" },
          "check failed 1 check failed: the condition of a 'requires' does not hold" },
        // What a function of an earlier line makes sure of
        { { "let f (g: (i: i64 where i > 0) -> i64): i64 = g 0", "f (fun n -> n)" },
          "check failed 1 check failed: the condition of the type does not hold" },
    });
    for (auto const& [source, expected]: samples)
    {
        CAPTURE(source);
        auto prompt = Prompt {};
        auto lines = endo::frontend::testing::PromptRunner {};
        auto last = std::string {};
        for (auto const line: source)
        {
            last = prompt.run(treeOf(lines.run(line)));
            last += prompt.around.output.take();
        }
        CHECK(last == expected);
    }
}

TEST_CASE("Engine.output_to_the_errors")
{
    auto prompt = Prompt {};
    CHECK(prompt.run(treeOfLine("echo a >&2")) == "completed 0 ");
    CHECK(prompt.around.errors.take() == "a\n");
    CHECK(prompt.around.output.take().empty());
}

TEST_CASE("Engine.words_of_functions")
{
    auto prompt = Prompt {};
    auto lines = endo::frontend::testing::PromptRunner {};
    auto const run = [&](std::string_view line) {
        auto const outcome = prompt.run(treeOf(lines.run(line)));
        return outcome + prompt.around.output.take();
    };
    CHECK(run("let ll ...args = & echo ...args") == "completed 0 ");
    CHECK(run("ll -a \"x y\"") == "completed 0 -a x y\n");
    CHECK(run("ll") == "completed 0 \n");
    CHECK(run("ll {a,b}x '*'") == "completed 0 ax bx *\n");

    auto const folder = prompt.around.directory.path().generic_string();
    for (auto const* const name: { "b 2.txt", "a.txt" })
        std::ofstream { prompt.around.directory / name } << "text";
    CHECK(run(std::format("ll 0 '{}'/*.txt 1", folder))
          == std::format("completed 0 0 {}/a.txt {}/b 2.txt 1\n", folder, folder));
    // Without a match, the function is not called.
    CHECK_FALSE(run(std::format("ll 0 '{}'/*.none", folder)).contains("completed"));

    CHECK(run("let at (first: str) ...rest = & echo (first + \":\") ...rest") == "completed 0 ");
    CHECK(run("at a b (1 + 2)") == "completed 0 a: b 3\n");
}

TEST_CASE("Engine.outcomes")
{
    auto prompt = Prompt {};
    CHECK(prompt.run(treeFile("prompt-commands/define")) == "completed 0 ");
    CHECK(prompt.counted() == "0 1 3 4 5 6 ");
    CHECK(prompt.run(treeFile("prompt-commands/use")) == "completed 0 ");
    CHECK(prompt.around.output.take().starts_with("41\n"));

    // What was defined before the failure stays.
    CHECK(prompt.run(treeFile("prompt-commands-that-fail/check"))
          == "check failed 1 check failed: division by zero");
    CHECK(prompt.counted() == "0 1 ");
    REQUIRE(prompt.last.place.has_value());
    CHECK(prompt.last.place->session == "session:check");
    CHECK(prompt.last.place->file.empty());
    CHECK(prompt.last.place->range.line == 6);
    CHECK(prompt.run(treeFile("prompt-commands-that-fail/use")) == "completed 0 ");
    CHECK(prompt.around.output.take() == "5\n");

    CHECK(prompt.run(treeFile("prompt-commands-that-fail/file")) == "failed 3 init.endo:1:1: no such thing");
    // A program says itself why it fails; one that is missing cannot.
    CHECK(prompt.run(sessionTree({ .name = "program", .statements = runProgram("exit 4") })) == "failed 4 ");
    CHECK(prompt.run(printingLastExitCode("code")) == "completed 0 ");
    CHECK(prompt.around.output.take() == "4\n");
    REQUIRE(prompt.around.system.variables.set("PATH", ""));
    CHECK(prompt.run(sessionTree({ .name = "missing", .statements = runProgram("exit 4") }))
              .ends_with("'endo-test-program' was not found"));
    CHECK(prompt.last.exitCode == 127);
    CHECK(prompt.run(treeFile("prompt-commands-that-fail/exit")) == "exited 1 ");

    // A name can be used once, so this cannot run.
    CHECK(prompt.run(printing("code", "never")).starts_with("abandoned 1 "));
    CHECK(prompt.counted() == "could not run");
    CHECK(prompt.around.output.take().empty());

    prompt.engine.setLastExitCode(7);
    CHECK(prompt.run(printingLastExitCode("set-code")) == "completed 0 ");
    CHECK(prompt.around.output.take() == "7\n");
    CHECK(prompt.around.errors.take().empty());
}

TEST_CASE("Engine.library_written_in_endo")
{
    // `ignore` is in the module `library/Prelude`, which runs before the first command that uses it, but not
    // again before the next one.
    auto prompt = Prompt {};
    for (auto const* const name: { "first", "second" })
    {
        auto const tree = sessionTree(
            { .name = name,
              .uses = R"((builtin "ignore" (type 5) (arity 1) (generics ())))",
              .statements = R"((callDirect (builtin "ignore") 0 @1:1-1:9 (typeArgs 1) (int 5 1 @1:1-1:9)))"
                            + printText(name) });
        CHECK(prompt.run(tree) == "completed 0 ");
        CHECK(prompt.around.output.take() == std::format("{}\n", name));
    }
}

TEST_CASE("Engine.modules")
{
    auto prompt = Prompt {};
    auto const greeting = treeFile("prompt-commands/Greeting");
    auto const importing = [](std::string const& name) {
        return sessionTree(
            { .name = name, .modules = R"((module "Greeting"))", .statements = printText(name) });
    };
    CHECK(prompt.run(importing("first"), { &greeting, 1 }) == "completed 0 ");
    CHECK(prompt.run(importing("second"), { &greeting, 1 }) == "completed 0 ");
    CHECK(prompt.around.output.take() == "hello from the module\nfirst\nsecond\n");

    // Nothing of a command runs whose module is missing.
    CHECK(prompt
              .run(sessionTree(
                  { .name = "third", .modules = R"((module "Missing"))", .statements = printText("never") }))
              .starts_with("abandoned 1 "));
    CHECK(prompt.counted() == "could not run");
    CHECK(prompt.around.output.take().empty());
}

TEST_CASE("Engine.layers")
{
    auto prompt = Prompt {};
    auto& variables = prompt.around.system.variables;
    CHECK(prompt.run(sessionTree(opening("prompt"))) == "completed 0 ");
    REQUIRE(variables.unset("OF_CONFIG"));

    CHECK(prompt.run(sessionTree(opening("config")), {}, Config) == "completed 0 ");
    CHECK(prompt.counted() == "0 1 ");
    CHECK(variables.get("OF_CONFIG") == "1");
    CHECK(prompt.engine.leave(Config).empty());
    CHECK(prompt.around.output.take() == "close config\n");
    CHECK_FALSE(variables.get("OF_CONFIG"));
    // Once only.
    CHECK(prompt.engine.leave(Config).empty());
    CHECK(prompt.around.output.take().empty());

    // A config that fails leaves nothing.
    auto failing = opening("failing");
    failing.statements += runProgram("exit 2");
    CHECK(prompt.run(sessionTree(failing), {}, Layer { 2 }) == "failed 2 ");
    CHECK(prompt.counted().empty());
    CHECK(prompt.around.output.take() == "close failing\n");
    CHECK_FALSE(variables.get("OF_CONFIG"));
    CHECK(prompt.last.closing.empty());

    // At the end, the last layer comes first, and in it the last command.
    CHECK(prompt.run(sessionTree(opening("prompt-2"))) == "completed 0 ");
    CHECK(prompt.run(sessionTree(opening("config-3")), {}, Layer { 3 }) == "completed 0 ");
    CHECK(prompt.engine.leaveAll().empty());
    CHECK(prompt.around.output.take() == "close config-3\nclose prompt-2\nclose prompt\n");
}

TEST_CASE("Engine.changed_variables")
{
    auto prompt = Prompt {};
    auto& variables = prompt.around.system.variables;
    auto lines = 0;
    auto const run = [&](std::string const& statements, Layer layer) {
        return prompt.run(sessionTree({ .name = std::format("line-{}", ++lines),
                                        .uses = R"((builtin "Env.set" (type 9) (arity 2) (generics)))",
                                        .statements = statements }),
                          {},
                          layer);
    };
    auto const set = [&](std::string_view value, Layer layer) {
        CHECK(run(setVariable("PATH", value), layer) == "completed 0 ");
    };
    auto const path = [&] {
        return variables.get("PATH").value_or("(none)");
    };
    constexpr auto Outer = Layer { 1 };
    constexpr auto Inner = Layer { 2 };
    REQUIRE(variables.set("PATH", "user"));

    // Also if the config sets it twice.
    set("config", Outer);
    set("config again", Outer);
    CHECK(prompt.engine.leave(Outer).empty());
    CHECK(path() == "user");
    CHECK(run(setVariable("PATH", "config") + runProgram("exit 2"), Outer).starts_with("failed "));
    CHECK(path() == "user");

    // What the user sets or removes meanwhile stays, also below what the config sets then.
    set("config", Outer);
    set("newer", Layer::Prompt);
    CHECK(prompt.engine.leave(Outer).empty());
    CHECK(path() == "newer");
    set("config", Outer);
    REQUIRE(variables.unset("PATH"));
    CHECK(prompt.engine.leave(Outer).empty());
    CHECK(path() == "(none)");
    set("config", Outer);
    set("user", Layer::Prompt);
    set("config", Outer);
    CHECK(prompt.engine.leave(Outer).empty());
    CHECK(path() == "user");

    // Layers can close in either order.
    set("outer", Outer);
    set("inner", Inner);
    CHECK(prompt.engine.leave(Inner).empty());
    CHECK(path() == "outer");
    set("inner", Inner);
    CHECK(prompt.engine.leave(Outer).empty());
    CHECK(path() == "inner");
    CHECK(prompt.engine.leave(Inner).empty());
    CHECK(path() == "user");
}

TEST_CASE("Engine.failures_while_a_failed_config_is_left")
{
    auto prompt = Prompt {};
    auto config = leavingOpenText("config", BrokenClosing);
    config.statements += runProgram("exit 2");
    CHECK(prompt.run(sessionTree(config), {}, Config) == "failed 2 ");
    REQUIRE(prompt.last.closing.size() == 1);
    CHECK(prompt.last.closing.front().message == "check failed: division by zero");
    REQUIRE(prompt.last.closing.front().place.has_value());
    CHECK(prompt.last.closing.front().place->session == "session:config");
    CHECK(prompt.engine.lastExitCode() == 2);
}

TEST_CASE("Engine.interrupt")
{
    auto prompt = Prompt {};
    auto questions = 0;
    prompt.around.host.isPressed = [&] {
        return ++questions == 3;
    };
    CHECK(prompt.run(sessionTree({ .name = "loop", .statements = std::string { EndlessLoop } }))
          == "cancelled 130 ");

    // A press that nobody has asked for yet does not end the next line.
    auto isPressed = true;
    prompt.around.host.isPressed = [&] {
        return std::exchange(isPressed, false);
    };
    prompt.engine.forgetInterrupt();
    CHECK(prompt.run(sessionTree({ .name = "next", .statements = runProgram("done") })) == "completed 0 ");
    CHECK(prompt.around.output.take() == "[done]\n");
}

TEST_CASE("Engine.complete")
{
    auto prompt = Prompt {};
    auto const complete = [&](std::string const& command, std::chrono::milliseconds limit) {
        return prompt.engine.complete(command, { "first" }, "start", limit);
    };
    constexpr auto Long = std::chrono::seconds { 10 };
    CHECK(complete("tool", Long)->empty());

    // One that suggests what is typed already, and one that never ends.
    auto const registering = [](std::string_view command, std::string_view before, int local) {
        return std::format(
            R"((callDirect (builtin "Completion.register") 0 @1:1-1:9 (typeArgs) (string "{}" 2 @1:1-1:9)
          (lambda 14 @1:1-1:9 (params ({} "arguments" 13) ({} "start" 2)) (captures) (notChecked)
            (block 11 @1:1-1:9 (cleanup) {}
              (list 11 @1:1-1:9
                (callDirect (builtin "Completion.entry") 10 @1:1-1:9 (typeArgs) (local {} 2 @1:1-1:9)))))))",
            command,
            local,
            local + 1,
            before,
            local + 1);
    };
    CHECK(
        prompt.run(sessionTree({
            .name = "completers",
            .records =
                R"((record "builtin" "Completion" 0 (field "text" 2) (field "description" 2) (field "detail" 2)))",
            .uses = R"((builtin "Completion.entry" (type 17) (arity 1) (generics))
                  (builtin "Completion.register" (type 16) (arity 2) (generics)))",
            .statements = registering("tool", "", 0) + registering("slow", EndlessLoop, 2),
        }))
        == "completed 0 ");
    CHECK(complete("tool", Long)
          == std::vector { Completion { .text = "start", .description = {}, .detail = {} } });
    auto const slow = complete("slow", std::chrono::milliseconds { 50 });
    REQUIRE_FALSE(slow.has_value());
    CHECK(slow.error().kind == Kind::Abandoned);

    // Those of a config are gone once it is left, and the one that it has replaced is back.
    auto const registerIn = [&](std::string const& name, std::string statements) {
        return prompt.run(
            sessionTree(
                { .name = name,
                  .records =
                      R"((record "builtin" "Completion" 0 (field "text" 2) (field "description" 2) (field "detail" 2)))",
                  .uses = R"((builtin "Completion.entry" (type 17) (arity 1) (generics))
                  (builtin "Completion.register" (type 16) (arity 2) (generics)))",
                  .statements = std::move(statements) }),
            {},
            Config);
    };
    CHECK(registerIn("config", registering("tool", EndlessLoop, 0) + registering("other", "", 2))
          == "completed 0 ");
    CHECK(complete("other", Long)->size() == 1);
    CHECK_FALSE(complete("tool", std::chrono::milliseconds { 50 }).has_value());
    CHECK(prompt.engine.leave(Config).empty());
    CHECK(complete("other", Long)->empty());
    CHECK(complete("tool", Long)->size() == 1);
}

TEST_CASE("Engine.functions_of_properties")
{
    auto prompt = Prompt {};
    auto lines = 0;
    auto const set =
        [&](std::string_view text, std::string_view before, Layer layer, bool isFailing = false) {
            return prompt.run(
                sessionTree({ .name = std::format("set-{}", ++lines),
                              .uses = R"((builtin "Prompt.setFunction" (type 22) (arity 2) (generics)))",
                              .statements = settingIndicator(text, before)
                                            + (isFailing ? runProgram("exit 2", 1) : std::string {}) }),
                {},
                layer);
        };
    auto const call = [&](std::chrono::milliseconds limit = std::chrono::seconds { 10 }) {
        return prompt.engine.callProperty("Prompt.indicator", limit);
    };
    CHECK(call() == std::nullopt);
    CHECK(set("> ", "", Layer::Prompt) == "completed 0 ");
    CHECK(call() == "> ");

    // That of a config hides it until the config is left, also if that sets it twice.
    CHECK(set("config ", "", Config) == "completed 0 ");
    CHECK(set("config again ", "", Config) == "completed 0 ");
    CHECK(call() == "config again ");
    CHECK(prompt.engine.leave(Config).empty());
    CHECK(call() == "> ");
    CHECK(set("failing ", "", Config, true) == "failed 2 ");
    CHECK(call() == "> ");

    // One that was set at the prompt meanwhile stays.
    CHECK(set("config ", "", Config) == "completed 0 ");
    CHECK(set("$ ", "", Layer::Prompt) == "completed 0 ");
    CHECK(prompt.engine.leave(Config).empty());
    CHECK(call() == "$ ");

    CHECK(set("never ", EndlessLoop, Layer::Prompt) == "completed 0 ");
    auto const endless = call(std::chrono::milliseconds { 50 });
    REQUIRE_FALSE(endless.has_value());
    CHECK(endless.error().kind == Kind::Abandoned);
}

TEST_CASE("Engine.config_with_a_preset")
{
    auto around = TestSurroundings {};
    auto properties = PresetOnly {};
    auto surroundings = around.get();
    surroundings.properties = &properties;
    auto engine = Engine::create(surroundings).value();
    auto lines = 0;
    auto const run = [&](std::string const& statements, Layer layer) {
        auto const tree = sessionTree({ .name = std::format("preset-{}", ++lines),
                                        .uses = R"((builtin "Prompt.set" (type 26) (arity 2) (generics ()))
    (builtin "Prompt.setFunction" (type 22) (arity 2) (generics)))",
                                        .statements = statements });
        CHECK(engine.run(tree, {}, layer).kind == Kind::Completed);
    };
    auto const indicator = [&] {
        return engine.callProperty("Prompt.indicator", std::chrono::seconds { 10 });
    };
    auto const preset = std::string { R"((callDirect (builtin "Prompt.set") 0 @1:1-1:9 (typeArgs 2)
  (string "Prompt.preset" 2 @1:1-1:9) (string "any" 2 @1:1-1:9)))" };

    // A config that sets a preset takes the function away only until it is left.
    run(settingIndicator("> ", ""), Layer::Prompt);
    run(preset, Config);
    CHECK(indicator() == std::nullopt);
    CHECK(engine.leave(Config).empty());
    CHECK(indicator() == "> ");

    // Also if it sets a function of its own, before or after that.
    run(settingIndicator("before ", "") + preset, Config);
    CHECK(indicator() == std::nullopt);
    run(settingIndicator("after ", ""), Config);
    CHECK(indicator() == "after ");
    CHECK(engine.leave(Config).empty());
    CHECK(indicator() == "> ");

    // What the user sets at the prompt meanwhile stays.
    run(preset, Config);
    run(settingIndicator("$ ", ""), Layer::Prompt);
    CHECK(engine.leave(Config).empty());
    CHECK(indicator() == "$ ");
    run(settingIndicator("config ", ""), Config);
    run(preset, Layer::Prompt);
    CHECK(engine.leave(Config).empty());
    CHECK(indicator() == std::nullopt);
}

TEST_CASE("Engine.release")
{
    auto const memory = GENERATE(endo::codegen::ValueMemory::Collected, endo::codegen::ValueMemory::Counted);
    auto prompt = Prompt { memory };
    CHECK(prompt.run(treeFile("released-values/define")) == "completed 0 ");
    prompt.engine.release(
        std::vector { endo::frontend::ReleasedDefinition { .session = "session:release", .name = "text" } });
    CHECK(prompt.run(treeFile("released-values/others")) == "completed 0 ");
    CHECK(prompt.around.output.take() == "5\n[1]\n");
    CHECK(
        prompt.run(treeFile("released-values/text")).contains("a value is used that the shell has released"));
}

TEST_CASE("Engine.jobs")
{
    auto prompt = Prompt {};
    auto lines = 0;
    auto const command = [&](std::string_view name) {
        auto const ending = prompt.run(runningBuiltin(std::format("command-{}", ++lines), name));
        return ending + prompt.around.output.take();
    };
    // Long enough to be seen running; the test waits for its end.
    CHECK(prompt.run(sessionTree({ .name = "start", .statements = runProgram("wait 3000", 0, "background") }))
          == "completed 0 ");
    CHECK(command("jobs") == "completed 0 [1]+ Running\tendo-test-program wait 3000\n");
    CHECK(command("wait").starts_with("completed 0 "));
    CHECK_FALSE(command("jobs").contains("Running"));
}

TEST_CASE("Engine.a_thousand_lines_leave_nothing")
{
    // Each line gives the shell a function and defines a text that hides the one before. There is room for
    // fewer handles than lines, and for less memory than all texts need. The
    // texts are computed, as a literal stays with its line. The interpreter starts such short
    // programs faster.
    auto const memory = GENERATE(endo::codegen::ValueMemory::Collected, endo::codegen::ValueMemory::Counted);
    constexpr auto Lines = 1'000;
    constexpr auto TextSize = std::size_t { 20'000 };
    auto around = TestSurroundings {};
    auto options = endo::runtime::SessionOptions {};
    options.engine = endo::runtime::EngineKind::Interpreter;
    options.limits.maxHostRoots = Lines / 2;
    options.limits.maxGcHeapBytes = Lines * TextSize / 2;
    auto session = endo::runtime::Session::create(options, around.host).value();
    auto const compile = [&](Tree const& tree) {
        return memory == endo::codegen::ValueMemory::Counted ? endo::codegen::compileCounted(tree, {})
                                                             : endo::codegen::compile(tree, {});
    };
    auto completed = 0;
    // How many counted values there are after a few lines. Later there must not be more.
    auto afterSome = std::optional<uint32_t> {};
    for (auto const number: std::views::iota(0, Lines))
    {
        auto const name = std::format("{}", number);
        auto module = compile(sessionTree(
            { .name = name,
              .uses =
                  R"((builtin "Prompt.setFunction" (type 22) (arity 2) (generics)) (builtin "repeat" (type 25) (arity 2) (generics)))",
              .declarations = R"((value 0 "x" outlivesCommand (type 2) (generics)))",
              .statements =
                  std::format(
                      R"((initTopLevel 0 0 @1:1-1:9 (callDirect (builtin "repeat") 2 @1:1-1:9 (typeArgs) (int {} 1 @1:1-1:9) (string "x" 2 @1:1-1:9))))",
                      TextSize)
                  + settingIndicator("> ", "") }));
        REQUIRE(module.has_value());
        if (session.run(*std::move(module)) == endo::runtime::Ending { endo::runtime::Completed {} })
            ++completed;
        session.release(std::array {
            endo::runtime::DefinitionName { .session = std::format("session:{}", name), .name = "x" } });
        if (number == Lines / 10)
            afterSome = session.countedObjects().value();
    }
    CHECK(completed == Lines);
    CHECK(session.countedObjects().value() == afterSome.value());
}

TEST_CASE("Engine.modules_that_do_not_complete")
{
    auto prompt = Prompt {};
    auto lines = 0;
    auto const import = [&](std::string const& module, Tree const& tree) {
        return prompt.run(sessionTree({ .name = std::format("import-{}", ++lines),
                                        .modules = std::format(R"((module "{}"))", module),
                                        .statements = printText("imported") }),
                          { &tree, 1 });
    };

    // It fails with an `Error`, which does not end the shell, and can be run again once it is corrected.
    CHECK(import("Needy", moduleTree("Needy", R"((exitWith function 0 @2:3-2:9 (case "Error" 7 @2:3-2:9
        (record ("code" "message") 6 @2:3-2:9 (int 5 1 @2:3-2:9) (string "missing" 2 @2:3-2:9)))))"))
          == "failed 5 Needy.endo:2:3: missing");
    CHECK(prompt.counted() == "could not run");
    CHECK(import("Needy", moduleTree("Needy", printText("corrected"))) == "completed 0 ");
    CHECK(prompt.around.output.take() == "corrected\nimported\n");
    CHECK(prompt.around.errors.take().empty());

    // The cleanup of a module can end it in another way than the `Error` that it is leaving with.
    CHECK(import("Closing", moduleTree("Closing", R"((tryFinally 0 @1:1-1:9
      (exitWith function 0 @2:3-2:9 (case "Error" 7 @2:3-2:9
        (record ("code" "message") 6 @2:3-2:9 (int 5 1 @2:3-2:9) (string "missing" 2 @2:3-2:9))))
      (callDirect (builtin "println") 0 @1:1-1:9 (typeArgs 1)
        (arith mod 1 @1:1-1:9 (marks (0 divisionByZero)) (int 1 1 @1:1-1:9) (int 0 1 @1:1-1:9)))))"))
          == "check failed 1 check failed: division by zero\nit was leaving with: Closing.endo:2:3: missing");

    // The built-in `exit` does end it.
    CHECK(import("Leaving",
                 moduleTree("Leaving",
                            R"((callDirect (builtin "exit") 0 @1:1-1:9 (typeArgs 0) (int 4 1 @1:1-1:9)))"))
          == "exited 4 ");
}

TEST_CASE("Engine.errors_that_were_told")
{
    // What the program has written stands for its own error, but not for what the user makes of it.
    auto prompt = Prompt {};
    auto lines = 0;
    auto const fail = [&](std::string_view message, std::string const& file) {
        auto const statements = std::format(R"((match 0 @1:1-1:9
      (command print 7 @1:1-1:9 (program @1:1-1:9 (string "endo-test-program" 2 @1:1-1:9)
        (string "exit" 2 @1:1-1:9) (string "4" 2 @1:1-1:9)))
      (arm (case "Ok" 7 @1:1-1:9 (bind 0 "" 0 @1:1-1:9)) (local 0 0 @1:1-1:9))
      (arm (case "Error" 7 @1:1-1:9 (record ("message") 6 @1:1-1:9 (bind 1 "text" 2 @1:1-1:9)))
        (exitWith function 0 @1:1-1:9 (case "Error" 7 @1:1-1:9
          (record ("code" "message") 6 @1:1-1:9 (int 4 1 @1:1-1:9) {}))))))",
                                            message);
        return prompt.run(sessionTree({ .name = std::format("fail-{}", ++lines),
                                        .file = file,
                                        .uses = R"((builtin "concat" (type 24) (arity 2) (generics)))",
                                        .statements = statements }));
    };
    constexpr auto Same = std::string_view { "(local 1 2 @1:1-1:9)" };
    constexpr auto Own = std::string_view {
        R"((callDirect (builtin "concat") 2 @1:1-1:9 (typeArgs) (string "backup failed: " 2 @1:1-1:9) (local 1 2 @1:1-1:9)))"
    };
    constexpr auto Longer = std::string_view {
        R"((callDirect (builtin "concat") 2 @1:1-1:9 (typeArgs) (local 1 2 @1:1-1:9) (string " and more" 2 @1:1-1:9)))"
    };
    CHECK(fail(Same, "") == "failed 4 ");
    CHECK(fail(Same, "init.endo") == "failed 4 ");
    CHECK(fail(Longer, "").ends_with(" and more"));
    CHECK(fail(Longer, "init.endo").ends_with(" and more"));
    CHECK(fail(Own, "").starts_with("failed 4 backup failed: "));
    CHECK(fail(Own, "init.endo").starts_with("failed 4 init.endo:1:1: backup failed: "));
}

TEST_CASE("Engine.variables_of_modules")
{
    auto prompt = Prompt {};
    auto& variables = prompt.around.system.variables;
    auto lines = 0;
    // The front end gives out each module once.
    auto const enter = [&](std::span<Tree const> modules) {
        return prompt.run(sessionTree({ .name = std::format("config-{}", ++lines),
                                        .modules = R"((module "Outer"))",
                                        .statements = printText("config") }),
                          modules,
                          Config);
    };
    auto trees = std::vector<Tree> {};
    trees.push_back(moduleTree("Outer", setVariable("SHARED", "outer"), R"((module "Inner"))"));
    trees.push_back(moduleTree("Inner", setVariable("SHARED", "inner") + setVariable("INNER", "1")));
    CHECK(enter(trees) == "completed 0 ");
    CHECK(prompt.engine.leave(Config).empty());
    CHECK_FALSE(variables.get("INNER"));

    CHECK(enter({}) == "completed 0 ");
    CHECK(variables.get("INNER") == "1");
    CHECK(variables.get("SHARED") == "outer");
    CHECK(prompt.engine.leave(Config).empty());
    CHECK_FALSE(variables.get("INNER"));
    CHECK_FALSE(variables.get("SHARED"));
}

TEST_CASE("Engine.interrupt_while_leaving")
{
    auto prompt = Prompt {};
    CHECK(prompt.run(leavingOpen("never", "(unit 0 @1:1-1:9)")) == "completed 0 ");
    CHECK(prompt.run(leavingOpen("endless", EndlessLoop)) == "completed 0 ");
    CHECK(prompt.run(leavingOpen("broken", BrokenClosing), {}, Config) == "completed 0 ");
    CHECK(prompt.run(leavingOpen("program", R"((match 0 @1:1-1:9 (command print 7 @1:1-1:9
        (program @1:1-1:9 (string "endo-test-program" 2 @1:1-1:9) (string "done" 2 @1:1-1:9)))
        (arm (wildcard 7 @1:1-1:9) (unit 0 @1:1-1:9))))"),
                     {},
                     Config)
          == "completed 0 ");

    // Pressed once while the first is closed, in the layer of the config, and once in the endless one.
    auto seen = std::string {};
    auto presses = 0;
    prompt.around.host.isPressed = [&] {
        seen += prompt.around.output.take();
        if (presses == (seen.contains("endless") ? 1 : 0))
        {
            ++presses;
            return true;
        }
        return false;
    };
    auto const failures = prompt.engine.leaveAll();
    CHECK(presses == 2);
    seen += prompt.around.output.take();
    CHECK(seen.contains("broken\n"));
    CHECK_FALSE(seen.contains("never"));
    // One warning, and each failure once.
    CHECK(prompt.around.errors.take() == endo::runtime::Interrupts::Warning);
    REQUIRE(failures.size() == 2);
    CHECK(failures[0].message == "check failed: division by zero");
    CHECK(failures[1].message == "the cleanup was abandoned after Ctrl-C");
}

TEST_CASE("Engine.newer_variables_than_those_of_modules")
{
    // Only what is missing is set again, and before a module that needs it runs.
    auto prompt = Prompt {};
    auto& variables = prompt.around.system.variables;
    auto lines = 0;
    auto const enter = [&](std::string_view module, std::span<Tree const> modules, Layer layer) {
        return prompt.run(sessionTree({ .name = std::format("config-{}", ++lines),
                                        .modules = std::format(R"((module "{}"))", module),
                                        .statements = printText("config") }),
                          modules,
                          layer);
    };
    REQUIRE(variables.set("FOLDERS", "old"));
    auto const common = moduleTree("Common",
                                   setVariable("FOLDERS", "module:old") + setVariable("HOST", "here")
                                       + setVariable("PORT", "1"));
    CHECK(enter("Common", { &common, 1 }, Config) == "completed 0 ");
    CHECK(prompt.engine.leave(Config).empty());
    REQUIRE(variables.set("FOLDERS", "new:module:old"));
    CHECK(enter("Common", {}, Config) == "completed 0 ");
    CHECK(variables.get("FOLDERS") == "new:module:old");
    CHECK(variables.get("HOST") == "here");

    // An inner config does not undo what the outer one has changed.
    REQUIRE(variables.set("HOST", "elsewhere"));
    CHECK(enter("Common", {}, Layer { 2 }) == "completed 0 ");
    CHECK(variables.get("HOST") == "elsewhere");
    // That is the user's now, and nobody takes it back.
    CHECK(prompt.engine.leaveAll().empty());
    CHECK(variables.get("HOST") == "elsewhere");

    CHECK_FALSE(variables.get("PORT"));

    std::ignore = prompt.around.output.take();
    auto const db = treeOf(R"((tree 3 "Db.endo" module
  (types (0 unit) (1 str) (2 (option 1)) (3 (fun 1 2)) (4 (var 0)) (5 (fun 4 0)))
  (uses (module "Common") (builtin "env" (type 3) (arity 1) (generics))
    (builtin "println" (type 5) (arity 1) (generics ())))
  (main (notChecked) (cleanup) (callDirect (builtin "println") 0 @1:1-1:9 (typeArgs 2)
    (callDirect (builtin "env") 2 @1:1-1:9 (typeArgs) (string "PORT" 1 @1:1-1:9))))))");
    CHECK(enter("Db", { &db, 1 }, Config) == "completed 0 ");
    CHECK(prompt.around.output.take() == "Some \"1\"\nconfig\n");

    // What the user has unset stays so, when the config is left and entered again.
    REQUIRE(variables.unset("PORT"));
    CHECK(prompt.engine.leave(Config).empty());
    CHECK(enter("Common", {}, Config) == "completed 0 ");
    CHECK_FALSE(variables.get("PORT"));
}

TEST_CASE("Engine.variables_of_modules_for_a_typed_line")
{
    auto prompt = Prompt {};
    auto& variables = prompt.around.system.variables;
    auto lines = 0;
    auto const enter = [&](std::span<Tree const> modules, Layer layer) {
        return prompt.run(sessionTree({ .name = std::format("line-{}", ++lines),
                                        .modules = R"((module "Common"))",
                                        .statements = printText("line") }),
                          modules,
                          layer);
    };
    auto const common = moduleTree("Common", setVariable("HOST", "here"));
    CHECK(enter({ &common, 1 }, Config) == "completed 0 ");
    CHECK(prompt.engine.leave(Config).empty());
    CHECK(enter({}, Layer::Prompt) == "completed 0 ");
    CHECK(variables.get("HOST") == "here");

    // Once only: it is the user's now.
    REQUIRE(variables.unset("HOST"));
    CHECK(enter({}, Layer::Prompt) == "completed 0 ");
    CHECK_FALSE(variables.get("HOST"));
}

TEST_CASE("Engine.completers_of_modules")
{
    // Each returns so many suggestions with an empty text, to tell them apart.
    auto prompt = Prompt {};
    auto lines = 0;
    auto const enter = [&](std::string_view module, std::span<Tree const> modules, Layer layer) {
        return prompt.run(sessionTree({ .name = std::format("line-{}", ++lines),
                                        .modules = std::format(R"((module "{}"))", module),
                                        .statements = printText("line") }),
                          modules,
                          layer);
    };
    auto const registering = [](std::string const& name, int count) {
        auto entries = std::string {};
        for ([[maybe_unused]] auto const entry: std::views::iota(0, count))
            entries += R"((record ("text" "description" "detail") 11 @1:1-1:9 (string "" 2 @1:1-1:9)
                (string "" 2 @1:1-1:9) (string "" 2 @1:1-1:9)))";
        return moduleTree(name,
                          std::format(R"((callDirect (builtin "Completion.register") 0 @1:1-1:9 (typeArgs)
      (string "tool" 2 @1:1-1:9)
      (lambda 15 @1:1-1:9 (params (0 "" 14) (1 "" 2)) (captures) (notChecked) (list 12 @1:1-1:9 {}))))",
                                      entries));
    };
    auto const suggested = [&] {
        return prompt.engine.complete("tool", {}, "", std::chrono::seconds { 10 })->size();
    };
    auto const own = registering("Own", 1);
    auto const other = registering("Other", 2);
    CHECK(enter("Own", { &own, 1 }, Layer::Prompt) == "completed 0 ");
    CHECK(enter("Other", { &other, 1 }, Config) == "completed 0 ");
    CHECK(suggested() == 2);
    CHECK(prompt.engine.leave(Config).empty());
    CHECK(suggested() == 1);
    CHECK(enter("Other", {}, Config) == "completed 0 ");
    CHECK(suggested() == 2);
    CHECK(prompt.engine.leave(Config).empty());
    CHECK(suggested() == 1);
    CHECK(enter("Other", {}, Layer::Prompt) == "completed 0 ");
    CHECK(suggested() == 2);
}

TEST_CASE("Engine.terminal")
{
    // `rm -i` only waits for an answer if there is somebody who can give one.
    auto prompt = Prompt {};
    auto const file = prompt.around.directory / "file";
    std::ofstream { file } << "text";
    std::ofstream { prompt.around.directory / "input" } << "y\n";
    auto const arguments = std::format("-i {}", file.generic_string());
    CHECK(prompt.run(runningBuiltin("before", "rm", arguments)) == "completed 0 ");
    CHECK(std::filesystem::exists(file));
    prompt.engine.setTerminal({ .inputIsTerminal = true });
    CHECK(prompt.run(runningBuiltin("after", "rm", arguments)) == "completed 0 ");
    CHECK_FALSE(std::filesystem::exists(file));
}
