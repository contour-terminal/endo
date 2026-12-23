// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/Engine.hpp>
#include <shell/engine/PromptLines.hpp>
#include <shell/engine/TestSurroundings.hpp>

#include <core/platform/Types.hpp>
#include <core/platform/WorkingDirectory.hpp>

#include <catch2/catch_test_macros.hpp>

#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <commands/Reader.hpp>
#include <frontend/Diagnostic.hpp>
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

    /// @param theMaker Makes a new tree each time.
    explicit FakePart(std::function<Tree()> theMaker): maker { std::move(theMaker) } {}

    std::shared_ptr<Tree> tree;  ///< Is given out once.
    std::function<Tree()> maker; ///< Used instead, if there is one.
    std::optional<PartEnd> after;
};

struct FakeLine
{
    InputStatus status = InputStatus::Ready;
    std::vector<FakePart> parts;
    std::vector<Diagnostic> diagnostics; ///< Besides the one that Faulty and Incomplete bring.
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
        Input(FakeTrees& all, FakeLine const& line):
            _all { &all }, _line { &line }, _diagnostics { line.diagnostics }
        {
            if (line.status == InputStatus::Faulty || line.status == InputStatus::Incomplete)
                _diagnostics.push_back(mistake("a mistake"));
        }

        [[nodiscard]] InputStatus status() const override { return _line->status; }

        [[nodiscard]] std::span<Diagnostic const> diagnostics() const override { return _diagnostics; }

        [[nodiscard]] std::span<endo::frontend::LeftOutStatement const> leftOut() const override
        {
            return {};
        }

        [[nodiscard]] std::span<endo::frontend::NeededFile const> neededFiles() const override { return {}; }

        [[nodiscard]] std::expected<std::optional<PromptPart>, std::vector<Diagnostic>> next(
            PartEnd previous, std::filesystem::path const& folder) override
        {
            _all->folders.push_back(folder);
            while (previous != PartEnd::Stopped && _position < _line->parts.size())
            {
                auto const& part = _line->parts[_position++];
                if (part.after && part.after != previous)
                    continue;
                if (part.maker)
                    return partOf(part.maker());
                if (!part.tree)
                    return std::unexpected { std::vector { mistake("a late mistake") } };
                return partOf(std::move(*part.tree));
            }
            return std::nullopt;
        }

      private:
        [[nodiscard]] static PromptPart partOf(Tree tree)
        {
            auto session = std::string { tree.moduleName() };
            return { .session = std::move(session),
                     .layer = Layer::Prompt,
                     .range = {},
                     .tree = std::move(tree),
                     .modules = {},
                     .notices = {} };
        }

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
    PromptLines lines { engine, trees, around.system.directory, messages, around.requests };

    /// Runs a line that is made of these parts.
    PromptLines::Result run(std::vector<FakePart> parts)
    {
        trees.lines.insert_or_assign("line", FakeLine { .parts = std::move(parts) });
        return lines.runLine("line");
    }

    /// Runs an input of these lines, whose end or failure follows.
    int runInput(std::vector<std::string> input, bool isReadable = true)
    {
        auto next = input.begin();
        return lines.runInput(
            [&]() -> std::expected<std::string, endo::commands::ReadError> {
                if (next != input.end())
                    return *next++;
                if (!isReadable)
                    return std::unexpected { endo::commands::ReadError::Failed };
                return std::string {};
            },
            around.host);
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

TEST_CASE("PromptLines.without_a_working_directory")
{
    /// A directory that is deleted while it is the working directory.
    class Deleted final: public core::platform::WorkingDirectory
    {
      public:
        [[nodiscard]] std::expected<void, core::platform::PlatformError> changeDirectory(
            std::filesystem::path const& /*path*/) override
        {
            return {};
        }

        [[nodiscard]] std::filesystem::path currentDirectory() const override
        {
            throw std::filesystem::filesystem_error {
                "deleted", std::make_error_code(std::errc::no_such_file_or_directory)
            };
        }
    };

    auto fixture = Fixture {};
    auto const deleted = Deleted {};
    auto lines =
        PromptLines { fixture.engine, fixture.trees, deleted, fixture.messages, fixture.around.requests };
    fixture.trees.lines.insert_or_assign("line", FakeLine { .parts = { { printing("a", "a") } } });
    CHECK(lines.runLine("line").exitCode == 0);
    CHECK(fixture.around.output.take() == "a\n");
    REQUIRE_FALSE(fixture.trees.folders.empty());
    CHECK(fixture.trees.folders.front().empty());
}

TEST_CASE("PromptLines.folders")
{
    // Each part is asked for with the working directory that the part before has left.
    auto fixture = Fixture {};
    auto const& directory = fixture.around.directory;
    std::filesystem::create_directory(directory / "inner");
    REQUIRE(fixture.around.system.directory.changeDirectory(directory.path()));
    auto const before = fixture.around.system.directory.currentDirectory();
    auto change =
        sessionTree({ .name = "cd", .commands = R"((command "cd"))", .statements = R"((match 0 @1:1-1:9
      (command print 7 @1:1-1:9 (builtinCommand "cd" @1:1-1:9 (string "inner" 2 @1:1-1:9)))
      (arm (wildcard 7 @1:1-1:9) (unit 0 @1:1-1:9))))" });
    auto const result = fixture.run({ { std::move(change) }, { printing("a", "a") } });
    CHECK(result.exitCode == 0);
    CHECK(fixture.trees.folders == std::vector { before, before / "inner", before / "inner" });
}

TEST_CASE("PromptLines.input")
{
    auto fixture = Fixture {};
    auto& [around, engine, trees, messages, lines] = fixture;
    trees.lines = { { "", { .status = InputStatus::Empty, .parts = {} } },
                    { "if x", { .status = InputStatus::Incomplete, .parts = {} } } };
    trees.lines["if x\ny"].parts.emplace_back(printing("joined", "joined"));
    trees.lines["last"].parts.emplace_back(
        sessionTree({ .name = "last", .statements = runProgram("exit 3") }));
    trees.lines["leave"].parts.emplace_back(treeFile("prompt-commands-that-fail/exit"));

    CHECK(fixture.runInput({ "\n", "if x\n", "y\r\n", "last" }) == 3);
    CHECK(around.output.take() == "joined\n");
    CHECK(messages.take().empty());

    CHECK(fixture.runInput({ "if x\n" }) == 1);
    CHECK(messages.take() == Texts { "a mistake in 'if x'" });
    CHECK(fixture.runInput({ "\n" }, false) == 1);
    CHECK(messages.take() == Texts { "endo: the input cannot be read" });
    CHECK(fixture.runInput({ "leave\n", "never\n" }) == 1);
}

TEST_CASE("PromptLines.source")
{
    auto fixture = Fixture {};
    auto& [around, engine, trees, messages, lines] = fixture;
    auto const& folder = around.directory;
    REQUIRE(around.system.directory.changeDirectory(folder.path()));
    // The text of each file is the line that FakeTrees knows.
    auto const file = [&](std::string const& name) -> FakeLine& {
        std::ofstream { folder / (name + ".endo") } << name;
        return trees.lines[name];
    };
    file("outer").parts.emplace_back(printing("outer", "outer"));
    file("outer").parts.emplace_back(runningBuiltin("nested", "source", "inner.endo"));
    file("outer").parts.emplace_back(printingLastExitCode("after-inner"));
    file("inner").parts.emplace_back(sessionTree({ .name = "inner", .statements = runProgram("exit 3") }));

    // A file runs right after the part that asks for it, and decides how that has ended.
    auto const nested = fixture.run({ { runningBuiltin("a", "source", "outer.endo") },
                                      { runningBuiltin("b", ".", "inner.endo"), PartEnd::Failed },
                                      { printing("c", "c"), PartEnd::Succeeded } });
    CHECK(nested.exitCode == 0);
    CHECK(around.output.take() == "outer\n3\nc\n");
    file("inner").parts.clear();
    file("inner").parts.emplace_back(sessionTree({ .name = "inner-2", .statements = runProgram("exit 3") }));
    CHECK(fixture
              .run({ { runningBuiltin("d", "source", "inner.endo") },
                     { printingLastExitCode("e"), PartEnd::Failed } })
              .exitCode
          == 0);
    CHECK(around.output.take() == "3\n");
    CHECK(messages.take().empty());

    CHECK(fixture.run({ { runningBuiltin("f", "source", "missing.endo") } }).exitCode == 1);
    CHECK(messages.take().front().starts_with("source: cannot read 'missing.endo': "));

    file("leave").parts.emplace_back(treeFile("prompt-commands-that-fail/exit"));
    CHECK(fixture.run({ { runningBuiltin("g", "source", "leave.endo") }, { printing("never", "never") } })
              .shellExit
          == 1);
    CHECK(around.output.take().empty());

    // One that runs itself comes to an end.
    auto count = 0;
    file("loop").parts.emplace_back(std::function<Tree()> {
        [&] { return runningBuiltin(std::format("loop-{}", ++count), "source", "loop.endo"); } });
    CHECK(fixture.run({ { runningBuiltin("h", "source", "loop.endo") } }).exitCode == 1);
    CHECK(count == 50);
    CHECK(messages.take() == Texts { "source: more than 50 files run each other" });
}

TEST_CASE("PromptLines.source_of_a_mistake")
{
    auto fixture = Fixture {};
    auto& [around, engine, trees, messages, lines] = fixture;
    auto const in = [](std::string file) {
        auto diagnostic = mistake("in " + file);
        diagnostic.file = std::move(file);
        return diagnostic;
    };
    trees.lines = { { "text",
                      { .status = InputStatus::Faulty,
                        .parts = {},
                        .diagnostics = { in("folder/a.endo"), in("folder/module.endo") } } } };

    // The text of a module is not known here, and that of the line would be wrong for it.
    CHECK(lines.runLine("text").exitCode == 1);
    CHECK(messages.take()
          == Texts { "in folder/a.endo in ''", "in folder/module.endo in ''", "a mistake in 'text'" });

    CHECK(lines
              .runFile("text",
                       std::filesystem::path { "folder" } / "a.endo",
                       endo::frontend::SessionFile::Sourced,
                       Layer::Prompt)
              .exitCode
          == 1);
    CHECK(messages.take()
          == Texts { "in folder/a.endo in 'text'", "in folder/module.endo in ''", "a mistake in 'text'" });
}
