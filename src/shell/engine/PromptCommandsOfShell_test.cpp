// SPDX-License-Identifier: Apache-2.0
#include <shell/ShellIntegration.hpp>
#include <shell/UserVariable.hpp>
#include <shell/engine/PromptCommandsOfShell.hpp>
#include <shell/engine/SourceRequests.hpp>
#include <shell/history/PersistentHistory.hpp>
#include <shell/testing/RecordingTTY.hpp>

#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>
#include <core/platform/testing/TestWorkingDirectory.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>
#include <core/tui/KeyBindings.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <commands/CommandError.hpp>
#include <commands/PromptCommands.hpp>
#include <platform/Streams.hpp>
#include <runtime/ValueDisplay.hpp>

using namespace endo;
using namespace endo::engine;
using commands::OutputPlace;
using commands::PromptRequest;
using Texts = std::vector<std::string>;

namespace
{

/// Notes what it is to show.
class NotingDisplay final: public runtime::ValueDisplay
{
  public:
    [[nodiscard]] endo::platform::WriteResult table(runtime::Table const& table) noexcept override
    {
        shown = std::format("table of {} columns, {} rows", table.columns.size(), table.rows.size());
        return endo::platform::WriteResult::Complete;
    }

    [[nodiscard]] endo::platform::WriteResult markdown(std::string_view content) noexcept override
    {
        shown = content.substr(0, content.find('\n'));
        return endo::platform::WriteResult::Complete;
    }

    [[nodiscard]] endo::platform::WriteResult text(std::string_view /*text*/) noexcept override
    {
        return endo::platform::WriteResult::Complete;
    }

    std::string shown;
};

/// The parts of a shell whose files are only in memory.
struct Parts
{
    Parts()
    {
        files.addDirectory("/home/a/project");
        files.addFile("/home/a/project/config.endo", "");
        files.addFile("/home/a/there", "");
        REQUIRE(environment.set("HOME", "/home/a"));
        history.setFilePath("/history.yaml");
    }

    core::platform::testing::InMemoryFileSystem files;
    core::platform::testing::TestProcessEnvironment environment;
    core::platform::testing::TestWorkingDirectory directory { "/home/a/project" };
    PersistentHistory history { files };
    core::tui::KeyBindings bindings = core::tui::KeyBindings::defaults();
    testing::RecordingTTY terminal { true };
    ShellIntegration integration { terminal, environment, {}, [] { return 1; } };
    core::tui::SyntaxHighlighterRegistry highlighters;
    SourceRequests sources { files, directory };
    NotingDisplay display;
    PromptCommandsOfShell commands { { .history = history,
                                       .bindings = bindings,
                                       .integration = integration,
                                       .sources = sources,
                                       .files = files,
                                       .workingDirectory = directory,
                                       .environment = environment,
                                       .highlighters = highlighters,
                                       .language = core::tui::LanguageId::Bash,
                                       .display = &display,
                                       .directoryConfig =
                                           [](std::span<endo::commands::CommandWord const> arguments) {
                                               return std::format("dirconfig got {}\n", arguments.size());
                                           } } };

    /// @return What a command prints, or its code and message.
    std::string run(PromptRequest request, Texts const& arguments, OutputPlace place = OutputPlace::Elsewhere)
    {
        auto const result = commands.run(request, endo::commands::writtenWords(arguments), place);
        return result ? *result : std::format("{}: {}", result.error().code, result.error().message);
    }

    /// Keeps a line that was typed in a directory.
    bool keep(std::string const& line, std::filesystem::path const& where = "/home/a/project")
    {
        return keepLine(
            history, line, core::platform::testing::TestWorkingDirectory { where.string() }, environment);
    }
};

} // namespace

TEST_CASE("PromptCommandsOfShell.history")
{
    auto parts = Parts {};
    CHECK(parts.keep("git status"));
    CHECK(parts.keep("cat /home/a/there", "/home/a"));
    CHECK(parts.keep("cat /home/a/gone", "/elsewhere"));
    CHECK_FALSE(parts.keep(" cat password"));
    CHECK_FALSE(parts.keep("\tcat password"));
    CHECK_FALSE(parts.keep(""));

    using enum PromptRequest;
    CHECK(parts.run(History, {})
          == "      1  git status\n      2  cat /home/a/there\n      3  cat /home/a/gone\n");
    CHECK(parts.run(History, { "1" }) == "      3  cat /home/a/gone\n");
    CHECK(parts.run(History, { "0" }) == "1: history: count must be a positive number");
    CHECK(parts.run(History, { "last" }) == "1: history: unknown subcommand 'last'");
    CHECK(parts.run(History, { "search" }) == "1: history: search requires a pattern");
    CHECK(parts.run(History, { "search", "--cwd" }) == "1: history: search requires a pattern");
    // Files that are gone hide a line, unless asked otherwise.
    CHECK(parts.run(History, { "search", "cat" }) == "cat /home/a/there\n");
    CHECK(parts.run(History, { "search", "--no-validate", "cat" }).contains("cat /home/a/gone\n"));
    // Only lines typed here or in a directory above.
    CHECK(parts.run(History, { "search", "--no-validate", "--cwd", "cat" }) == "cat /home/a/there\n");
    CHECK(parts.run(History, { "--help" }).starts_with("# history\n"));

    CHECK(parts.run(History, { "1" }, OutputPlace::Terminal).starts_with("  \033[32m    3\033[m  "));
    REQUIRE(parts.environment.set("NO_COLOR", "1"));
    CHECK(parts.run(History, { "1" }, OutputPlace::Terminal) == "      3  cat /home/a/gone\n");

    CHECK(parts.run(History, { "clear" }).empty());
    CHECK(parts.run(History, {}).empty());
}

TEST_CASE("PromptCommandsOfShell.bind")
{
    auto parts = Parts {};
    using enum PromptRequest;
    CHECK(parts.run(Bind, {}).starts_with("key  "));
    CHECK(parts.run(Bind, { "ctrl+y", "yank" }).empty());
    CHECK(parts.run(Bind, { "--list" }).contains("yank "));
    CHECK(parts.run(Bind, { "-r", "ctrl+y" }).empty());
    CHECK_FALSE(parts.run(Bind, { "-l" }).contains("ctrl+y "));
    CHECK(parts.run(Bind, { "--reset" }).empty());
    CHECK(parts.run(Bind, {}).contains("ctrl+y "));

    CHECK(parts.run(Bind, { "ctrl+nokey", "yank" }) == "1: bind: invalid key chord: ctrl+nokey");
    CHECK(parts.run(Bind, { "-r", "ctrl+nokey" }) == "1: bind: invalid key chord: ctrl+nokey");
    CHECK(parts.run(Bind, { "ctrl+y", "dance" }).starts_with("1: bind: unknown action: dance\n"));
    CHECK(parts.run(Bind, { "ctrl+y" }).starts_with("1: bind: requires key and action arguments\n"));
    CHECK(parts.run(Bind, { "-r" }) == "1: bind: -r requires a key argument");

    CHECK(parts.run(Bind, {}, OutputPlace::Terminal).empty());
    CHECK(parts.display.shown.starts_with("table of 2 columns, "));
    CHECK(parts.run(Bind, { "--help" }, OutputPlace::Terminal).empty());
    CHECK(parts.display.shown == "# bind");
    CHECK(parts.run(Bind, { "--help" }).starts_with("# bind\n"));
}

TEST_CASE("PromptCommandsOfShell.what_others_do")
{
    auto parts = Parts {};
    CHECK(parts.run(PromptRequest::Source, { "config.endo" }).empty());
    auto const sources = parts.sources.take();
    REQUIRE(sources.size() == 1);
    CHECK(sources.front().path == "/home/a/project/config.endo");
    CHECK(parts.run(PromptRequest::DirectoryConfig, { "allow", "x" }) == "dirconfig got 2\n");
    parts.commands.setUserVariable("NAME", "bar");
    CHECK(parts.terminal.output().contains("\033]1337;SetUserVar=NAME=YmFy\033\\"));
}

TEST_CASE("UserVariable.text")
{
    auto environment = core::platform::testing::TestProcessEnvironment {};
    CHECK(userVariableText(environment, "NAME", "bar") == "\033]1337;SetUserVar=NAME=YmFy\033\\");
    REQUIRE(environment.set("TMUX", "/run/tmux,1,0"));
    CHECK(userVariableText(environment, "NAME", "bar").starts_with("\033Ptmux;"));
}
