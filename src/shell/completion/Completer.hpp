// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/completion/BuiltinArgumentCompleter.hpp>
#include <shell/completion/CommandCompleter.hpp>
#include <shell/completion/CommandSpecCompleter.hpp>
#include <shell/completion/CompletionProvider.hpp>
#include <shell/completion/FileCompleter.hpp>
#include <shell/completion/HistoryCompleter.hpp>
#include <shell/completion/VariableCompleter.hpp>
#include <shell/history/History.hpp>

#include <endo-language/ide/CompletionContext.hpp>
#include <endo-language/ide/CompletionItem.hpp>

#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/WorkingDirectory.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <commands/Table.hpp>
#include <platform/ProcessProvider.hpp>

namespace endo
{

/// @brief Makes the completer for the options, subcommands and arguments of the commands that Endo knows.
/// @param processProvider Lists running programs; must outlive the result.
/// @param pathCommands Lists the programs in the search path; must outlive the result.
/// @param env The environment; must outlive the result.
/// @param language Whose commands it knows, see createBuiltinSpecs().
/// @return The completer.
[[nodiscard]] std::unique_ptr<CommandSpecCompleter> createCommandSpecCompleter(
    ProcessProvider& processProvider,
    PathCommandIndex const& pathCommands,
    core::platform::ProcessEnvironment const& env,
    commands::Availability language);

/// @brief What the language of the prompt tells the completers of commands.
struct CommandKnowledge
{
    /// Its own words that stand where a command does, and the names of its built-in commands.
    std::vector<CompletionCandidate> names;
    /// Whether no argument of a command is a file.
    std::function<bool(std::string const& command)> takesNoFiles;
    /// See createBuiltinSpecs().
    commands::Availability language = commands::Availability::StrictLanguage;
};

/// @brief Configuration for the completion system.
struct CompletionConfig
{
    bool insertCommonPrefix = false; ///< Insert common prefix before showing menu.
    size_t maxSuggestions = 50;      ///< Maximum completions to return.
};

/// @brief Orchestrates completion providers and generates suggestions.
///
/// The Completer is the main entry point for the completion system.
/// It manages multiple providers and combines their results.
class Completer
{
  public:
    /// @brief Constructs a completer with default providers.
    /// @param env The environment for variable and command completion.
    /// @param workingDirectory The working directory history suggestions are ranked against.
    /// @param history The history for history-based suggestions.
    /// @param fs Filesystem used to enumerate $PATH executables and to validate
    ///           required paths in history-based suggestions.
    /// @param knowledge What the language knows about commands. Its other names need a provider of their own,
    ///                  see addProvider().
    Completer(core::platform::ProcessEnvironment const& env,
              core::platform::WorkingDirectory const& workingDirectory,
              History const& history,
              core::platform::FileSystem const& fs,
              CommandKnowledge knowledge);

    /// @brief Registers an additional completion provider.
    /// @param provider The provider to add.
    void addProvider(std::unique_ptr<CompletionProvider> provider);

    /// @brief Gets all completions for the current input state.
    /// @param input The input line.
    /// @param cursorPosition The cursor byte offset.
    /// @return List of completion items, sorted by relevance.
    [[nodiscard]] std::vector<CompletionItem> complete(std::string_view input, size_t cursorPosition) const;

    /// @brief Gets the best single suggestion for ghost text.
    /// @param input The input line.
    /// @param cursorPosition The cursor byte offset.
    /// @return The best suggestion suffix to append, or nullopt.
    [[nodiscard]] std::optional<std::string> suggest(std::string_view input, size_t cursorPosition) const;

    /// @brief Sets the completion configuration.
    void setConfig(CompletionConfig config);

    /// @brief Returns the current configuration.
    [[nodiscard]] CompletionConfig const& config() const;

    /// @brief Returns the analyzed context for the current input.
    /// @param input The input line.
    /// @param cursorPosition The cursor byte offset.
    [[nodiscard]] static CompletionContext analyzeContext(std::string_view input, size_t cursorPosition);

    /// @brief Takes and clears any errors from the last scripted completion execution.
    /// @return Formatted error messages, or empty if no scripted completer ran or no errors.
    [[nodiscard]] std::vector<std::string> takeLastErrors();

  private:
    /// Owned platform process provider used by the pkill process-name query.
    /// Kept alive for the lifetime of the CommandSpecCompleter that references it.
    std::unique_ptr<ProcessProvider> _processProvider;

    /// The single $PATH scan, shared by CommandCompleter and PathCommandQueryProvider.
    /// Declared before _providers so it outlives everything that borrows it.
    PathCommandIndex _pathCommands;

    std::vector<std::unique_ptr<CompletionProvider>> _providers;
    CompletionConfig _config;

    /// @brief Gathers completions from all applicable providers.
    [[nodiscard]] std::vector<CompletionItem> gatherCompletions(CompletionContext const& ctx) const;

    /// @brief Finds the common prefix among completions.
    [[nodiscard]] static std::string findCommonPrefix(std::vector<CompletionItem> const& items);
};

} // namespace endo
