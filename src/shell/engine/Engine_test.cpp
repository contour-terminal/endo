// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/Engine.hpp>
#include <shell/engine/TestSurroundings.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <codegen/Compiler.hpp>
#include <frontend/prompt/PromptTypes.hpp>
#include <runtime/Session.hpp>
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
    TestSurroundings around;
    Engine engine = Engine::create(around.get()).value();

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

/// The layer of a directory config.
constexpr auto Config = Layer { 1 };

/// A file that sets the variable OF_CONFIG and opens something, whose closing function prints `close` and the
/// name.
SessionText opening(std::string const& name)
{
    auto declarations = std::format(R"((record "session:{}" "Door" 0 (closedBy (topLevel 0)) (field "name" 2))
  (function 0 "close" outlivesCommand (type 19) (arity 1) (generics) (params (0 "door" 18)) (captures) (notChecked)
    (callDirect (builtin "println") 0 @1:1-1:9 tail (typeArgs 2) (field "name" 2 @1:1-1:9 (local 0 18 @1:1-1:9))))
  (value 1 "door" outlivesCommand (type 18) (generics)))",
                                    name);
    auto statements = std::format(R"((callDirect (builtin "Env.set") 0 @1:1-1:9 (typeArgs)
    (string "OF_CONFIG" 2 @1:1-1:9) (string "1" 2 @1:1-1:9))
  (initTopLevel 1 0 @1:1-1:9 (record ("name") 18 @1:1-1:9 (string "close {}" 2 @1:1-1:9))))",
                                  name);
    return { .name = name,
             .file = ".local-env.endo",
             .modules = {},
             .records = {},
             .uses = R"((builtin "Env.set" (type 9) (arity 2) (generics)))",
             .declarations = std::move(declarations),
             .cleanup = "(1 (topLevel 0))",
             .statements = std::move(statements) };
}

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

} // namespace

TEST_CASE("Engine.outcomes")
{
    auto prompt = Prompt {};
    CHECK(prompt.run(treeFile("prompt-commands/define")) == "completed 0 ");
    CHECK(prompt.counted() == "0 1 3 4 5 6 ");
    CHECK(prompt.run(treeFile("prompt-commands/use")) == "completed 0 ");
    CHECK(prompt.around.output.take().starts_with("41\n"));

    // What was defined before the failure stays.
    CHECK(prompt.run(treeFile("prompt-commands-that-fail/check"))
          == "check failed 1 check failed: divisionByZero");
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
    CHECK(prompt.engine.leave(Config) == Outcome {});
    CHECK(prompt.around.output.take() == "close config\n");
    CHECK_FALSE(variables.get("OF_CONFIG"));
    // Once only.
    CHECK(prompt.engine.leave(Config) == Outcome {});
    CHECK(prompt.around.output.take().empty());

    // A config that fails leaves nothing.
    auto failing = opening("failing");
    failing.statements += runProgram("exit 2");
    CHECK(prompt.run(sessionTree(failing), {}, Layer { 2 }) == "failed 2 ");
    CHECK(prompt.counted().empty());
    CHECK(prompt.around.output.take() == "close failing\n");
    CHECK_FALSE(variables.get("OF_CONFIG"));

    // At the end, the last layer comes first, and in it the last command.
    CHECK(prompt.run(sessionTree(opening("prompt-2"))) == "completed 0 ");
    CHECK(prompt.run(sessionTree(opening("config-3")), {}, Layer { 3 }) == "completed 0 ");
    CHECK(prompt.engine.leaveAll() == Outcome {});
    CHECK(prompt.around.output.take() == "close config-3\nclose prompt-2\nclose prompt\n");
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
    CHECK(prompt.engine.leave(Config) == Outcome {});
    CHECK(call() == "> ");
    CHECK(set("failing ", "", Config, true) == "failed 2 ");
    CHECK(call() == "> ");

    // One that was set at the prompt meanwhile stays.
    CHECK(set("config ", "", Config) == "completed 0 ");
    CHECK(set("$ ", "", Layer::Prompt) == "completed 0 ");
    CHECK(prompt.engine.leave(Config) == Outcome {});
    CHECK(call() == "$ ");

    CHECK(set("never ", EndlessLoop, Layer::Prompt) == "completed 0 ");
    auto const endless = call(std::chrono::milliseconds { 50 });
    REQUIRE_FALSE(endless.has_value());
    CHECK(endless.error().kind == Kind::Abandoned);
}

TEST_CASE("Engine.release")
{
    auto prompt = Prompt {};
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
        auto const ending = prompt.run(sessionTree(
            { .name = std::format("command-{}", ++lines),
              .commands = std::format(R"((command "{}"))", name),
              .statements =
                  std::format(R"((match 0 @1:1-1:9 (command print 7 @1:1-1:9 (builtinCommand "{}" @1:1-1:9))
        (arm (case "Ok" 7 @1:1-1:9 (bind 0 "" 0 @1:1-1:9)) (local 0 0 @1:1-1:9))
        (arm (case "Error" 7 @1:1-1:9 (bind 1 "" 6 @1:1-1:9))
          (exitWith function 0 @1:1-1:9 (case "Error" 7 @1:1-1:9 (local 1 6 @1:1-1:9))))))",
                              name) }));
        return ending + prompt.around.output.take();
    };
    // Long enough to be seen running; the test waits for its end.
    CHECK(prompt.run(sessionTree({ .name = "start", .statements = runProgram("wait 3000", 0, "background") }))
          == "completed 0 ");
    CHECK(command("jobs") == "completed 0 [1]+ Running\tendo-test-program wait 3000\n");
    CHECK(command("wait").starts_with("completed 0 "));
    CHECK_FALSE(command("jobs").contains("Running"));
}

TEST_CASE("Engine.a_thousand_lines_leave_no_handles")
{
    // There is room for fewer handles than lines, and each line gives the shell a function. The interpreter
    // starts such short programs faster.
    auto around = TestSurroundings {};
    auto options = endo::runtime::SessionOptions {};
    options.engine = endo::runtime::EngineKind::Interpreter;
    options.limits.maxHostRoots = 500;
    auto session = endo::runtime::Session::create(options, around.host).value();
    auto completed = 0;
    for (auto const number: std::views::iota(0, 1'000))
    {
        auto module = endo::codegen::compile(
            sessionTree({ .name = std::format("{}", number),
                          .uses = R"((builtin "Prompt.setFunction" (type 22) (arity 2) (generics)))",
                          .statements = settingIndicator("> ", "") }),
            {});
        REQUIRE(module.has_value());
        if (session.run(*std::move(module)) == endo::runtime::Ending { endo::runtime::Completed {} })
            ++completed;
    }
    CHECK(completed == 1'000);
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
    CHECK(fail(Same, "") == "failed 4 ");
    CHECK(fail(Same, "init.endo") == "failed 4 ");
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
    CHECK(prompt.engine.leave(Config) == Outcome {});
    CHECK_FALSE(variables.get("INNER"));

    CHECK(enter({}) == "completed 0 ");
    CHECK(variables.get("INNER") == "1");
    CHECK(variables.get("SHARED") == "outer");
    CHECK(prompt.engine.leave(Config) == Outcome {});
    CHECK_FALSE(variables.get("INNER"));
    CHECK_FALSE(variables.get("SHARED"));
}
