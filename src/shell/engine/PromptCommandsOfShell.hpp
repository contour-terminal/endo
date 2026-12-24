// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/ShellIntegration.hpp>
#include <shell/engine/SourceRequests.hpp>
#include <shell/history/PersistentHistory.hpp>

#include <core/Environment.hpp>
#include <core/platform/FileSystem.hpp>
#include <core/platform/WorkingDirectory.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>
#include <core/tui/KeyBindings.hpp>

#include <cstddef>
#include <expected>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <commands/CommandError.hpp>
#include <commands/CommandWord.hpp>
#include <commands/PromptCommands.hpp>

/// @file PromptCommandsOfShell.hpp
/// What `history`, `bind`, `source`, `dirconfig` and `set-user-var` do in the shell.

namespace endo::runtime
{
class ValueDisplay;
}

namespace endo::engine
{

/// Does the work of `dirconfig`: gets its arguments, and returns what it prints or what is wrong.
using DirectoryConfigCommand = std::function<std::expected<std::string, commands::CommandError>(
    std::span<commands::CommandWord const> arguments)>;

/// The parts of the shell that the commands of the prompt work on. All of them must outlive whoever has them.
struct PromptCommandParts
{
    PersistentHistory& history;                               ///< The lines that were typed.
    core::tui::KeyBindings& bindings;                         ///< The keys of the input line.
    ShellIntegration const& integration;                      ///< What tells the terminal variables.
    SourceRequests& sources;                                  ///< Notes what `source` asks for.
    core::platform::FileSystem const& files;                  ///< For the files that lines name.
    core::platform::WorkingDirectory const& workingDirectory; ///< Where relative paths start.
    core::Environment const& environment;                     ///< Where the home directory is.
    core::tui::SyntaxHighlighterRegistry const& highlighters; ///< Knows the language of the lines.
    core::tui::LanguageId language {};                        ///< The language of the lines.
    /// Shows tables and markdown on a terminal; null if they are printed as text.
    runtime::ValueDisplay* display = nullptr;
    DirectoryConfigCommand directoryConfig = nullptr; ///< Empty if there are no directory configs.
};

/// The commands of the prompt that need the shell.
class PromptCommandsOfShell final: public commands::PromptCommands
{
  public:
    /// @param parts What they work on.
    explicit PromptCommandsOfShell(PromptCommandParts parts): _parts { std::move(parts) } {}

    [[nodiscard]] std::expected<std::string, commands::CommandError> run(
        commands::PromptRequest request,
        std::span<commands::CommandWord const> arguments,
        commands::OutputPlace place) override;

    void setUserVariable(std::string_view name, std::string_view value) override;

  private:
    using Result = std::expected<std::string, commands::CommandError>;

    [[nodiscard]] Result history(std::span<commands::CommandWord const> arguments,
                                 commands::OutputPlace place);
    [[nodiscard]] Result searchHistory(std::span<commands::CommandWord const> arguments,
                                       commands::OutputPlace place);
    [[nodiscard]] Result bind(std::span<commands::CommandWord const> arguments, commands::OutputPlace place);
    [[nodiscard]] Result listBindings(commands::OutputPlace place) const;
    [[nodiscard]] Result help(std::string_view markdown, commands::OutputPlace place) const;
    [[nodiscard]] std::string lastLines(std::size_t count, commands::OutputPlace place) const;
    [[nodiscard]] std::string colored(std::string const& line) const;
    [[nodiscard]] bool hasColors(commands::OutputPlace place) const;

    PromptCommandParts _parts;
};

/// Keeps a typed line, with the directory it was typed in and the files it names. One that begins with a
/// blank is not kept, so that nobody has to clear up after a line with a password.
/// @param history Where to.
/// @param line The line as it was typed.
/// @param workingDirectory The working directory when it was typed.
/// @param environment Where the home directory is.
/// @return Whether it was kept. Only then History::markLastResult() is about this line.
bool keepLine(History& history,
              std::string const& line,
              core::platform::WorkingDirectory const& workingDirectory,
              core::Environment const& environment);

} // namespace endo::engine
