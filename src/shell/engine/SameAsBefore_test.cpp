// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/PromptCommandsOfShell.hpp>
#include <shell/engine/SourceRequests.hpp>
#include <shell/testing/InjectedShell.hpp>
#include <shell/testing/RecordingTTY.hpp>

#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>
#include <core/platform/testing/TestWorkingDirectory.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>
#include <core/tui/KeyBindings.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <commands/PromptCommands.hpp>

/// Today's shell and the commands for the one on Isoline print the same. Goes with today's shell.
TEST_CASE("engine.same_as_before")
{
    using enum endo::commands::PromptRequest;
    auto const typed = std::to_array<std::string_view>({ "git status", "ls /test", "git log" });
    for (auto const& [line, request, arguments]:
         std::vector<std::tuple<std::string, endo::commands::PromptRequest, std::vector<std::string>>> {
             { "history | cat", History, {} },
             { "history 2 | cat", History, { "2" } },
             { "history search git | cat", History, { "search", "git" } },
             { "bind", Bind, {} },
             { "bind --list", Bind, { "--list" } },
         })
    {
        CAPTURE(line);
        // `history` needs a handle to write to, and `bind` cannot stand in a pipeline.
        auto terminal = endo::TestPTY {};
        auto noTerminal = endo::testing::RecordingTTY { false };
        auto& output = request == History ? static_cast<endo::TTY&>(terminal) : noTerminal;
        auto files = core::platform::testing::InMemoryFileSystem {};
        auto environment = core::platform::testing::TestProcessEnvironment {};
        auto directory = core::platform::testing::TestWorkingDirectory { "/test" };
        auto before = endo::Shell { output, environment, directory, files };
        endo::testing::seedInjectedShell(files, environment, before);
        auto bindings = core::tui::KeyBindings::defaults();
        auto history = endo::PersistentHistory { files };
        for (auto const text: typed)
        {
            before.history.add(std::string { text });
            history.add(std::string { text });
        }
        CHECK(before.execute(line) == 0);
        auto expected = request == History ? terminal.output() : noTerminal.output();
        std::erase(expected, '\r');

        auto sources = endo::engine::SourceRequests { files, directory };
        auto const highlighters = core::tui::SyntaxHighlighterRegistry {};
        auto const integration = endo::ShellIntegration { terminal, environment, {}, [] { return 1; } };
        auto commands = endo::engine::PromptCommandsOfShell { { .history = history,
                                                                .bindings = bindings,
                                                                .integration = integration,
                                                                .sources = sources,
                                                                .files = files,
                                                                .workingDirectory = directory,
                                                                .environment = environment,
                                                                .highlighters = highlighters } };
        auto const result = commands.run(request, arguments, endo::commands::OutputPlace::Elsewhere);
        REQUIRE(result.has_value());
        CHECK(*result == expected);
    }
}
