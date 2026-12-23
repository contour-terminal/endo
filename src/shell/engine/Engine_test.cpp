// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/Engine.hpp>
#include <shell/engine/TestSurroundings.hpp>

#include <core/platform/NativeFileSystem.hpp>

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
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Checker.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/prompt/PromptCheck.hpp>
#include <frontend/prompt/PromptScope.hpp>
#include <frontend/prompt/PromptTypes.hpp>
#include <frontend/prompt/TestPrompt.hpp>
#include <frontend/syntax/PromptLine.hpp>
#include <runtime/Session.hpp>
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

TEST_CASE("Engine.library_modules")
{
    auto prompt = Prompt {};
    auto const& files = core::platform::NativeFileSystem::instance();
    auto modules = endo::frontend::FileModuleSource { files, {} };
    auto checker = endo::frontend::Checker { endo::frontend::Catalogue::builtIn(), modules };
    auto const results = checker.check("println (distinct [1; 1; 2])", "init.endo");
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
    auto prompt = Prompt {};
    REQUIRE(prompt.around.system.variables.set("NAME", "world"));
    CHECK(prompt.run(treeOfLine("cat <<EOF\nhello $NAME\nEOF")) == "completed 0 ");
    CHECK(prompt.around.output.take() == "hello world\n");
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
