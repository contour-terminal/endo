// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/ShellIntegration.hpp>
#include <shell/history/PersistentHistory.hpp>

#include <core/Environment.hpp>
#include <core/platform/FileSystem.hpp>
#include <core/platform/WorkingDirectory.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>
#include <core/tui/KeyBindings.hpp>

#include <expected>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <commands/CommandError.hpp>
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
using DirectoryConfigCommand =
    std::function<std::expected<std::string, commands::CommandError>(std::span<std::string const> arguments)>;

/// The parts of the shell that the commands of the prompt work on. All of them must outlive whoever has them.
struct PromptCommandParts
{
    PersistentHistory& history;                               ///< The lines that were typed.
    core::tui::KeyBindings& bindings;                         ///< The keys of the input line.
    ShellIntegration const& integration;                      ///< What tells the terminal variables.
    core::platform::FileSystem const& files;                  ///< For the files that lines and `source` name.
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
        std::span<std::string const> arguments,
        commands::OutputPlace place) override;

    void setUserVariable(std::string_view name, std::string_view value) override;

    /// @return The files that `source` has asked for since the last call, as absolute paths, in this order.
    ///         They run once the part that asked for them has ended.
    [[nodiscard]] std::vector<std::filesystem::path> takeSources() { return std::exchange(_sources, {}); }

  private:
    using Result = std::expected<std::string, commands::CommandError>;

    [[nodiscard]] Result history(std::span<std::string const> arguments, commands::OutputPlace place);
    [[nodiscard]] Result searchHistory(std::span<std::string const> arguments, commands::OutputPlace place);
    [[nodiscard]] Result bind(std::span<std::string const> arguments, commands::OutputPlace place);
    [[nodiscard]] Result listBindings(commands::OutputPlace place) const;
    [[nodiscard]] Result source(std::string const& file);
    [[nodiscard]] Result help(std::string_view markdown, commands::OutputPlace place) const;
    [[nodiscard]] std::string lastLines(std::size_t count, commands::OutputPlace place) const;
    [[nodiscard]] std::string colored(std::string const& line) const;
    [[nodiscard]] bool hasColors(commands::OutputPlace place) const;

    PromptCommandParts _parts;
    std::vector<std::filesystem::path> _sources;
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
