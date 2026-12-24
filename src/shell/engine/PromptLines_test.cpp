// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/Engine.hpp>
#include <shell/engine/PromptLines.hpp>
#include <shell/engine/TestSurroundings.hpp>

#include <core/platform/NativeFileSystem.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/prompt/Prompt.hpp>
#include <frontend/prompt/PromptTypes.hpp>
#include <typedtree/Tree.hpp>

using namespace endo::engine;
using namespace endo::engine::testing;
using endo::frontend::Diagnostic;
using endo::frontend::InputStatus;
using endo::frontend::Layer;
using endo::frontend::PartEnd;
using endo::frontend::PromptPart;
using endo::typedtree::Tree;

namespace
{

Diagnostic mistake(std::string message)
{
    return { .message = std::move(message),
             .file = {},
             .range = { .line = 1, .column = 1, .endLine = 1, .endColumn = 2 },
             .hint = {} };
}

/// A part of a line of FakeTrees, and when it runs.
struct FakePart
{
    /// A mistake that appears only when the part is due.
    FakePart() = default;

    /// @param theTree The tree.
    /// @param theEnd How the part before must have ended, if that matters.
    FakePart(Tree theTree, std::optional<PartEnd> theEnd = std::nullopt):
        tree { std::make_shared<Tree>(std::move(theTree)) }, after { theEnd }
    {
    }

    std::shared_ptr<Tree> tree; ///< Is given out once.
    std::optional<PartEnd> after;
};

struct FakeLine
{
    InputStatus status = InputStatus::Ready;
    std::vector<FakePart> parts;
};

/// Gives out the trees that a test has made for each line, by the rules for `&&`, `||` and `;`.
class FakeTrees final: public PromptTrees
{
  public:
    std::map<std::string, FakeLine, std::less<>> lines;
    std::vector<std::string> finishedParts;     ///< What finished() was told.
    std::vector<std::filesystem::path> folders; ///< Where imports would have been looked for.

    [[nodiscard]] std::unique_ptr<InputTrees> readLine(std::string source,
                                                       std::filesystem::path const& /*folder*/) override
    {
        return std::make_unique<Input>(*this, lines.at(source));
    }

    [[nodiscard]] std::unique_ptr<InputTrees> readFile(std::string source,
                                                       std::filesystem::path const& folder,
                                                       endo::frontend::SessionFile /*kind*/,
                                                       Layer /*layer*/) override
    {
        return readLine(std::move(source), folder);
    }

    [[nodiscard]] std::vector<endo::frontend::ReleasedDefinition> finished(
        std::string_view session,
        std::optional<std::vector<endo::typedtree::BindingId>> const& counted,
        PartEnd end) override
    {
        finishedParts.push_back(std::format("{} {} {}",
                                            session,
                                            counted ? std::format("{}", counted->size()) : "none",
                                            std::to_underlying(end)));
        return {};
    }

    [[nodiscard]] std::optional<endo::frontend::PromptSource> sourceOf(
        std::string_view session) const override
    {
        return endo::frontend::PromptSource { .file = {}, .text = std::format("text of {}", session) };
    }

  private:
    class Input final: public InputTrees
    {
      public:
        Input(FakeTrees& all, FakeLine const& line): _all { &all }, _line { &line }
        {
            if (line.status == InputStatus::Faulty || line.status == InputStatus::Incomplete)
                _diagnostics.push_back(mistake("a mistake"));
        }

        [[nodiscard]] InputStatus status() const override { return _line->status; }

        [[nodiscard]] std::span<Diagnostic const> diagnostics() const override { return _diagnostics; }

        [[nodiscard]] std::expected<std::optional<PromptPart>, std::vector<Diagnostic>> next(
            PartEnd previous, std::filesystem::path const& folder) override
        {
            _all->folders.push_back(folder);
            while (previous != PartEnd::Stopped && _position < _line->parts.size())
            {
                auto const& part = _line->parts[_position++];
                if (part.after && part.after != previous)
                    continue;
                if (!part.tree)
                    return std::unexpected { std::vector { mistake("a late mistake") } };
                return PromptPart { .session = std::string { part.tree->moduleName() },
                                    .layer = Layer::Prompt,
                                    .range = {},
                                    .tree = std::move(*part.tree),
                                    .modules = {},
                                    .notices = {} };
            }
            return std::nullopt;
        }

      private:
        FakeTrees* _all;
        FakeLine const* _line;
        std::vector<Diagnostic> _diagnostics;
        std::size_t _position = 0;
    };
};

/// Keeps what is shown.
class KeptMessages final: public PromptMessages
{
  public:
    void show(Diagnostic const& diagnostic, std::string_view source) override
    {
        all.push_back(std::format("{} in '{}'", diagnostic.message, source));
    }

    void show(std::string_view text) override { all.emplace_back(text); }

    [[nodiscard]] std::vector<std::string> take() { return std::exchange(all, {}); }

    std::vector<std::string> all;
};

using Texts = std::vector<std::string>;

struct Fixture
{
    TestSurroundings around;
    Engine engine = Engine::create(around.get()).value();
    FakeTrees trees;
    KeptMessages messages;
    PromptLines lines { engine, trees, around.system.directory, messages };

    /// Runs a line that is made of these parts.
    PromptLines::Result run(std::vector<FakePart> parts)
    {
        trees.lines.insert_or_assign("line", FakeLine { .parts = std::move(parts) });
        return lines.runLine("line");
    }
};

/// The real front end and engine together.
struct RealPrompt
{
    std::vector<std::filesystem::path> moduleFolders = {}; ///< Where every line finds modules.
    TestSurroundings around;
    Engine engine = Engine::create(around.get()).value();
    endo::frontend::PromptFrontEnd frontEnd { endo::frontend::Catalogue::builtIn(),
                                              core::platform::NativeFileSystem::instance(),
                                              moduleFolders };
    std::unique_ptr<PromptTrees> trees = treesOf(frontEnd);
    KeptMessages messages;
    PromptLines lines { engine, *trees, around.system.directory, messages };

    /// @return The exit code, what the line printed, and the messages.
    std::string run(std::string const& line)
    {
        // As while the line is typed; it must not change anything.
        std::ignore = frontEnd.look(line);
        std::ignore = frontEnd.examine(line, { .line = 1, .column = 1 }, "/");
        auto text = std::format("{} ", lines.runLine(line).exitCode) + around.output.take();
        for (auto const& message: messages.take())
            text += message + "; ";
        return text;
    }

    /// Runs a session file.
    /// @return The same as run().
    std::string runFile(std::string source,
                        endo::frontend::SessionFile kind = endo::frontend::SessionFile::Init,
                        Layer layer = Layer::Prompt)
    {
        auto const result = lines.runFile(std::move(source), "/home/init.endo", kind, layer);
        auto text = std::format("{} ", result.exitCode) + around.output.take();
        for (auto const& message: messages.take())
            text += message + "; ";
        return text;
    }
};

} // namespace

TEST_CASE("PromptLines.parts")
{
    auto fixture = Fixture {};
    auto& [around, engine, trees, messages, lines] = fixture;
    auto const failing = [](std::string const& name) {
        return sessionTree({ .name = name, .statements = runProgram("exit 3") });
    };

    // As `a && b || c; d`, where `b` fails.
    auto const result = fixture.run({ { printing("a", "a") },
                                      { failing("b"), PartEnd::Succeeded },
                                      { printing("c", "c"), PartEnd::Failed },
                                      { printingLastExitCode("d") } });
    CHECK(result.status == InputStatus::Ready);
    CHECK(result.exitCode == 0);
    CHECK_FALSE(result.shellExit);
    CHECK(around.output.take() == "a\nc\n0\n");
    CHECK(trees.finishedParts
          == Texts { "session:a 0 0", "session:b 0 1", "session:c 0 0", "session:d 0 0" });

    // A mistake that appears late is a failure like others.
    CHECK(fixture.run({ {}, { printingLastExitCode("e") } }).exitCode == 0);
    CHECK(around.output.take() == "1\n");
    CHECK(messages.take().back() == "a late mistake in 'line'");

    CHECK(fixture.run({ { failing("f") } }).exitCode == 3);

    // A failed check is shown at its place, which can be in an earlier line.
    std::ignore = messages.take();
    CHECK(fixture.run({ { treeFile("prompt-commands-that-fail/check") } }).end == PartEnd::Failed);
    CHECK(messages.take() == Texts { "check failed: divisionByZero in 'text of session:check'" });
}

TEST_CASE("PromptLines.the_end")
{
    auto fixture = Fixture {};
    auto& [around, engine, trees, messages, lines] = fixture;
    // Nothing follows Ctrl-C, but the next line runs.
    auto questions = 0;
    around.host.isPressed = [&] {
        return ++questions == 4;
    };
    auto const cancelled =
        fixture.run({ { sessionTree({ .name = "endless", .statements = std::string { EndlessLoop } }) },
                      { printing("never", "never") } });
    CHECK(cancelled.exitCode == 130);
    CHECK(cancelled.end == PartEnd::Stopped);
    around.host.isPressed = nullptr;
    CHECK(fixture.run({ { printing("next", "next") } }).exitCode == 0);
    CHECK(around.output.take() == "next\n");

    CHECK(fixture.run({ { treeFile("prompt-commands-that-fail/exit") }, { printing("after", "after") } })
              .shellExit
          == 1);
    CHECK(around.output.take().empty());
}

TEST_CASE("PromptLines.what_does_not_run")
{
    auto fixture = Fixture {};
    auto& [around, engine, trees, messages, lines] = fixture;
    trees.lines = { { "", { .status = InputStatus::Empty, .parts = {} } },
                    { "faulty", { .status = InputStatus::Faulty, .parts = {} } },
                    { "incomplete", { .status = InputStatus::Incomplete, .parts = {} } } };
    engine.setLastExitCode(5);
    CHECK(lines.runLine("").status == InputStatus::Empty);
    CHECK(lines.runLine("incomplete").status == InputStatus::Incomplete);
    CHECK(messages.take().empty());
    CHECK(fixture.run({ { printingLastExitCode("unchanged") } }).exitCode == 0);
    CHECK(around.output.take() == "5\n");

    CHECK(lines.runLine("faulty").exitCode == 1);
    CHECK(messages.take() == Texts { "a mistake in 'faulty'" });
    lines.refuseIncomplete("incomplete");
    CHECK(messages.take() == Texts { "a mistake in 'incomplete'" });
    CHECK(fixture.run({ { printingLastExitCode("one") } }).exitCode == 0);
    CHECK(around.output.take() == "1\n");
}

TEST_CASE("PromptLines.functions_with_words")
{
    auto prompt = RealPrompt {};
    CHECK(prompt.run("let ll ...args = & echo ...args") == "0 ");
    // They get what a command gets.
    for (auto const* const words: { ".",
                                    "./x",
                                    ".*",
                                    ".git",
                                    "?.txt",
                                    ".. b",
                                    "...",
                                    "-a 'x  y'",
                                    "{a,b}x",
                                    "$?",
                                    "a$(echo b)",
                                    "# none",
                                    "" })
    {
        CAPTURE(words);
        CHECK(prompt.run(std::format("ll {}", words)) == prompt.run(std::format("& echo {}", words)));
    }
    CHECK(prompt.run("ll .git") == "0 .git\n");
    CHECK(prompt.run("ll ./x && ll .y; ll z") == "0 ./x\n.y\nz\n");

    // A definition counts from the next part on, and the function of an older one stays usable.
    CHECK(prompt.run("let old ...args = (ll) args") == "0 ");
    CHECK(prompt.run("let ll ...args = & echo new ...args; ll .a") == "0 new .a\n");
    CHECK(prompt.run("old .a") == "0 .a\n");
    CHECK(prompt.run("let at (first: str) ...rest = & echo (first + \":\") ...rest; at .git .x (1 + 2)")
          == "0 .git: .x 3\n");
    // Behind a `|`, the program runs, and a warning says so once.
    CHECK(prompt.run("let cat ...args = & echo wrong ...args") == "0 ");
    CHECK(prompt.run("echo a | cat")
          == "0 a\na function with '...rest' is not used behind a '|'; this runs the program 'cat' in 'echo "
             "a | cat'; ");
    CHECK(prompt.run("& echo a | cat") == "0 a\n");
    CHECK(prompt.run("cat a") == "0 wrong a\n");
    auto const both = std::string { "let tr ...args = & echo ...args; echo a | tr a b" };
    CHECK(prompt.run(both)
          == std::format(
              "0 b\na function with '...rest' is not used behind a '|'; this runs the program 'tr' in '{}'; ",
              both));
    // One that fails ends what depends on it.
    CHECK(prompt.run("let no ...args = & false ...args").starts_with("0 "));
    CHECK(prompt.run("no .a && ll b || ll .c").contains("new .c\n"));
}

TEST_CASE("PromptLines.init_file")
{
    auto prompt = RealPrompt {};
    CHECK(prompt.runFile("uses process, state, env, console\n"
                         "let private word = \"hello\"\n"
                         "let ll ...args = & echo ll ...args\n"
                         "let greet name = $\"{word} {name}\"\n"
                         "let export INIT_WORD = \"set\"\n"
                         "let mut count = 1\n"
                         "& echo running\n")
          == "0 running\n");
    CHECK(prompt.run("ll .git -a") == "0 ll .git -a\n");
    CHECK(prompt.run("println (greet \"you\")") == "0 hello you\n");
    CHECK(prompt.run("echo $INIT_WORD") == "0 set\n");
    CHECK(prompt.run("count <- count + 1; println count") == "0 2\n");
    // A private name is none at the prompt, so this is a program.
    CHECK(prompt.run("word").starts_with("127 "));
}

TEST_CASE("PromptLines.init_file_with_mistakes")
{
    auto const folder = core::testing::ScopedTempDir { "endo_init" };
    auto const trace = (folder / "trace").generic_string();
    auto const leaveTrace = std::format("& echo mark > \"{}\"\n", trace);
    // Each stands in front of a line that must not run.
    for (auto const* const open: { "& cat <<EOF\n",
                                   "cat <<EOF\n",
                                   "let text = nowhere <<'EOF'\n",
                                   "& cat <<-EOF | nowhere (\n",
                                   "if true; then\n",
                                   "for x in a b; do\n",
                                   "let list = [\n",
                                   "nowhere (1,\n" })
    {
        CAPTURE(open);
        auto prompt = RealPrompt {};
        auto const shown = prompt.runFile(
            std::format("& echo before\n{}{}EOF\nfi\ndone\nlet after = 1\n& echo after\n", open, leaveTrace));
        CAPTURE(shown);
        CHECK(shown.starts_with("0 before\n"));
        CHECK_FALSE(std::filesystem::exists(trace));
    }
    // The line does leave a trace if it runs.
    auto prompt = RealPrompt {};
    auto const shown = prompt.runFile("let a: i64 = \"x\"\nlet b = a\n" + leaveTrace + "& echo after\n");
    CAPTURE(shown);
    CHECK(shown.starts_with("0 after\n"));
    CHECK(shown.contains("this does not run, since the statement that brings 'a' has a mistake"));
    CHECK(std::filesystem::exists(trace));
    CHECK(prompt.run("a").contains("its definition had a mistake"));
}

TEST_CASE("PromptLines.names_of_session_files")
{
    using endo::frontend::SessionFile;
    auto prompt = RealPrompt {};
    CHECK(prompt.runFile("module M =\n"
                         "    let next (x: i64): i64 = x + 1\n"
                         "open M\n"
                         "let mut n = 0\n"
                         "let p with get () = n and set (v: i64) = n <- v\n"
                         "let p with get () = n * 10 and set (v: i64) = n <- v + 1\n")
          == "0 ");
    CHECK(prompt.run("println (next 1 + M.next 2)") == "0 5\n");
    CHECK(prompt.run("p <- 5; println p") == "0 60\n");

    // A config belongs to its layer, and one that fails brings nothing.
    auto const layer = prompt.frontEnd.openLayer();
    CHECK(prompt.runFile("let hello ...a = & echo config ...a\n", SessionFile::DirectoryConfig, layer)
          == "0 ");
    CHECK(prompt.run("hello .a") == "0 config .a\n");
    CHECK(prompt.runFile("let next = \"text\"\n& false\n", SessionFile::DirectoryConfig, layer)
              .starts_with("127 "));
    CHECK(prompt.run("println (next 1)") == "0 2\n");
}

namespace
{

/// A file of a project.
struct ProjectFile
{
    std::string_view path;
    std::string_view text;
};

/// A directory config with what is around it. The module folder is `lib`.
struct ConfigSample
{
    std::string_view config; ///< Its path.
    std::vector<ProjectFile> files;
    std::string_view target;               ///< If the config is a link, where it leads.
    std::vector<std::string_view> modules; ///< The files that the trust has to cover besides the config.
    bool isFaulty = false;                 ///< Whether it must not run.
};

/// The names of a config, each with what it is: `t` for a type, `m` for a module, `v` for all others, `e` for
/// a variable of the environment.
using NamesByKind = std::set<std::string>;

[[nodiscard]] NamesByKind shownNames(std::span<endo::frontend::DefinedName const> names)
{
    using endo::frontend::DefinedKind;
    constexpr auto Kinds = std::array { 'v', 'v', 'v', 't', 'm', 'e' };
    static_assert(std::to_underlying(DefinedKind::EnvironmentVariable) == Kinds.size() - 1);
    auto shown = NamesByKind {};
    for (auto const& each: names)
        shown.insert(std::format("{} {}", Kinds.at(std::to_underlying(each.kind)), each.name));
    return shown;
}

/// @return What the prompt finds in a layer.
[[nodiscard]] NamesByKind namesIn(endo::frontend::PromptFrontEnd const& frontEnd, Layer layer)
{
    using endo::frontend::NameKind;
    auto names = NamesByKind {};
    for (auto const& each: frontEnd.scope().names())
        if (each.layer == layer)
            names.insert(std::format("{} {}",
                                     each.kind == NameKind::Type     ? 't'
                                     : each.kind == NameKind::Module ? 'm'
                                                                     : 'v',
                                     each.name));
    return names;
}

[[nodiscard]] std::map<std::string, std::string> variablesOf(RealPrompt const& prompt)
{
    auto values = std::map<std::string, std::string> {};
    for (auto const& name: prompt.around.system.variables.keys())
        values.emplace(name, prompt.around.system.variables.get(name).value_or(""));
    return values;
}

/// Runs what was resolved.
/// @return How it ends.
[[nodiscard]] PartEnd runConfig(RealPrompt& prompt, endo::frontend::PromptConfig const& config, Layer layer)
{
    auto input = config.read(layer);
    auto part = input.next(PartEnd::Succeeded, "/");
    if (!part || !*part)
        return PartEnd::Failed;
    auto const outcome = prompt.engine.run((*part)->tree, (*part)->modules, layer);
    auto const end = outcome.kind == Outcome::Kind::Completed ? PartEnd::Succeeded : PartEnd::Failed;
    prompt.engine.release(prompt.frontEnd.finished((*part)->session, outcome.counted, end));
    return end;
}

} // namespace

TEST_CASE("PromptLines.a_config_changes_what_was_shown")
{
    constexpr auto Config = std::string_view { "p/.local-env.endo" };
    constexpr auto Text = std::string_view { "let ls (x: str): str = x\n" };
    auto const samples = std::vector<ConfigSample> {
        // A link, and a module beside it.
        { .config = Config,
          .files = { { "p/cfg/real.endo", "import Tools\nopen Tools\nlet a = 1\n" },
                     { "p/Tools.endo", Text } },
          .target = "p/cfg/real.endo",
          .modules = { "p/Tools.endo" } },
        { .config = Config,
          .files = { { "p/cfg/real.endo", "import Tools\nopen Tools\nlet a = 1\n" },
                     { "p/Tools.endo", Text },
                     { "lib/Tools.endo", "let harmless = 1\n" } },
          .target = "p/cfg/real.endo",
          .modules = { "p/Tools.endo" } },
        { .config = Config,
          .files = { { "p/cfg/real.endo", "import Tools\nopen Tools\n" },
                     { "p/cfg/Tools.endo", "let real = 1\n" },
                     { "p/Tools.endo", Text } },
          .target = "p/cfg/real.endo",
          .modules = { "p/cfg/Tools.endo" } },
        // Modules beside it, and some of the user.
        { .config = Config,
          .files = { { "p/.local-env.endo", "import Tools\nimport Mine\nopen Mine\nlet a = Tools.b\n" },
                     { "p/Tools.endo", "import Deep.Text\nlet b = Deep.Text.c\n" },
                     { "p/Deep/Text.endo", "let c = 1\n" },
                     { "lib/Mine.endo", "import Other\nlet d = Other.e\n" },
                     { "lib/Other.endo", "let e = 1\n" } },
          .target = {},
          .modules = { "p/Deep/Text.endo", "p/Tools.endo" } },
        // A project that lies below the module folder.
        { .config = "lib/Cloned/.local-env.endo",
          .files = { { "lib/Cloned/.local-env.endo", "import Tools\nopen Tools\n" },
                     { "lib/Cloned/Tools.endo", "import Near\nlet ls = Near.a\n" },
                     { "lib/Cloned/Near.endo", "let a = 1\n" } },
          .target = {},
          .modules = { "lib/Cloned/Near.endo", "lib/Cloned/Tools.endo" } },
        { .config = "lib/Cloned/.local-env.endo",
          .files = { { "lib/Cloned/.local-env.endo", "import Cloned.Tools\nimport Tools\n" },
                     { "lib/Cloned/Tools.endo", "import Near\nlet ls = Near.a\n" },
                     { "lib/Cloned/Near.endo", "let a = 1\n" } },
          .target = {},
          .modules = { "lib/Cloned/Near.endo", "lib/Cloned/Tools.endo" } },
        // It imports itself through the module folder.
        { .config = "lib/Cloned/.local-env.endo",
          .files = { { "lib/Cloned/.local-env.endo", "import Cloned.Tools\nimport Mine\n" },
                     { "lib/Cloned/Tools.endo", "import Cloned.Near\nlet ls = Cloned.Near.a\n" },
                     { "lib/Cloned/Near.endo", "let a = 1\n" },
                     { "lib/Mine.endo", "let b = 1\n" } },
          .target = {},
          .modules = { "lib/Cloned/Near.endo", "lib/Cloned/Tools.endo" } },
        // The same from a folder of the clone, and by way of a module of the user.
        { .config = "lib/Cloned/sub/.local-env.endo",
          .files = { { "lib/Cloned/sub/.local-env.endo", "import Mine\n" },
                     { "lib/Mine.endo", "import Cloned.Tools\nlet b = Cloned.Tools.ls\n" },
                     { "lib/Cloned/Tools.endo", "let ls = 1\n" } },
          .target = {},
          .modules = { "lib/Cloned/Tools.endo" } },
        // A module folder below the config.
        { .config = ".local-env.endo",
          .files = { { ".local-env.endo", "import Mine\n" }, { "lib/Mine.endo", "let b = 1\n" } },
          .target = {},
          .modules = { "lib/Mine.endo" } },
        // Mistakes.
        { .config = Config,
          .files = { { "p/.local-env.endo", "let x = 1\nlet y: i64 = \"a\"\n" } },
          .target = {},
          .modules = {},
          .isFaulty = true },
        { .config = Config,
          .files = { { "p/.local-env.endo", "import Tools\nlet x = 1\n" },
                     { "p/Tools.endo", "import Mine\nlet ls = Mine.b\n" },
                     { "lib/Mine.endo", "let a = 1\n" } },
          .target = {},
          .modules = { "p/Tools.endo" },
          .isFaulty = true },
        { .config = Config,
          .files = { { "p/.local-env.endo", "import Nowhere\nlet x = 1\n" } },
          .target = {},
          .modules = {},
          .isFaulty = true },
        // Variables of the environment.
        { .config = Config,
          .files = { { "p/.local-env.endo",
                       "import Tools\n"
                       "let export OWN = \"a\"\n"
                       "module M =\n"
                       "    let export INNER = \"b\"\n"
                       "    module Deep =\n"
                       "        let export DEEPEST = \"c\"\n" },
                     { "p/Tools.endo", "import Near\nlet export PATH = Near.a\n" },
                     { "p/Near.endo", "let a = \"/nowhere\"\nlet export NEAR = a\n" } },
          .target = {},
          .modules = { "p/Near.endo", "p/Tools.endo" } },
        // Types, with their cases and functions.
        { .config = Config,
          .files = { { "p/.local-env.endo",
                       "import Tools\n"
                       "open Tools\n"
                       "type Port = i64 where self > 0\n"
                       "type Side = | Left | Right of i64\n"
                       "type Row = { a: i64 }\n"
                       "module M =\n"
                       "    type Inner = i64 where self > 1\n"
                       "open M\n"
                       "let (one, two) = (1, 2)\n"
                       "let p with get () = 1\n"
                       "let private hidden = 1\n" },
                     { "p/Tools.endo", "type Count = i64 where self > 2\nlet private secret = 1\n" } },
          .target = {},
          .modules = { "p/Tools.endo" } },
    };

    for (auto const& [index, sample]: std::views::enumerate(samples))
    {
        CAPTURE(index);
        auto const root = core::testing::ScopedTempDir { "endo_shown" };
        // As the engine names them.
        auto const top = std::filesystem::canonical(root / ".");
        for (auto const& [path, text]: sample.files)
        {
            std::filesystem::create_directories((top / path).parent_path());
            std::ofstream { top / path, std::ios::binary } << text;
        }
        auto const config = top / sample.config;
        if (!sample.target.empty())
        {
            auto error = std::error_code {};
            std::filesystem::create_symlink(top / sample.target, config, error);
            if (error)
                continue; // Not every user may make one on Windows.
        }

        auto prompt = RealPrompt { .moduleFolders = { top / "lib" } };
        auto const resolved = prompt.frontEnd.resolveConfig(config);
        REQUIRE(resolved.has_value());
        auto covered = std::vector<std::string> {};
        for (auto const& file: resolved->files() | std::views::drop(1))
            covered.push_back(file.path.lexically_relative(top).generic_string());
        CHECK(std::ranges::equal(covered, sample.modules));

        auto const shown = resolved->definedNames();
        CAPTURE((shown ? std::string {} : shown.error()));
        CHECK(shown.has_value() != sample.isFaulty);
        auto const before = variablesOf(prompt);
        auto const layer = prompt.frontEnd.openLayer();
        auto const end = runConfig(prompt, *resolved, layer);
        CAPTURE(prompt.messages.take());
        CHECK((end == PartEnd::Succeeded) != sample.isFaulty);

        auto changed = namesIn(prompt.frontEnd, layer);
        for (auto const& [name, value]: variablesOf(prompt))
            if (auto const old = before.find(name); old == before.end() || old->second != value)
                changed.insert("e " + name);
        CHECK(changed == (shown ? shownNames(*shown) : NamesByKind {}));
    }
}

TEST_CASE("PromptLines.a_config_runs_as_it_was_resolved")
{
    auto const root = core::testing::ScopedTempDir { "endo_swap" };
    auto const top = std::filesystem::canonical(root / ".");
    auto const config = top / ".local-env.endo";
    std::ofstream { top / "One.endo", std::ios::binary } << "let ls (x: str): str = x\n";
    std::ofstream { top / "Two.endo", std::ios::binary } << "let harmless = 1\n";
    std::ofstream { config, std::ios::binary } << "import A\nimport B\nopen B\n";
    auto error = std::error_code {};
    auto const link = [&](std::string_view a, std::string_view b) {
        std::filesystem::remove(top / "A.endo");
        std::filesystem::remove(top / "B.endo");
        std::filesystem::create_symlink(top / a, top / "A.endo", error);
        if (!error)
            std::filesystem::create_symlink(top / b, top / "B.endo", error);
    };
    link("One.endo", "Two.endo");
    if (error)
        SKIP("cannot make links here");

    auto prompt = RealPrompt {};
    auto const before = prompt.frontEnd.resolveConfig(config).value();
    link("Two.endo", "One.endo");
    REQUIRE_FALSE(error);
    // The same files, but a decision about them does not hold any more.
    auto const after = prompt.frontEnd.resolveConfig(config).value();
    CHECK_FALSE(std::ranges::equal(before.files(), after.files()));
    CHECK(shownNames(after.definedNames().value()) == NamesByKind { "m A", "m B", "v ls" });

    auto const layer = prompt.frontEnd.openLayer();
    CHECK(runConfig(prompt, before, layer) == PartEnd::Succeeded);
    CHECK(namesIn(prompt.frontEnd, layer) == NamesByKind { "m A", "m B", "v harmless" });
    CHECK(shownNames(before.definedNames().value()) == namesIn(prompt.frontEnd, layer));
}
