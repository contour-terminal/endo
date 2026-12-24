// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/completion/CompletionProvider.hpp>
#include <shell/completion/PathCommandIndex.hpp>
#include <shell/history/History.hpp>

#include <endo-language/ide/CompletionItem.hpp>

#include <core/platform/ProcessEnvironment.hpp>

#include <string>
#include <vector>

namespace endo
{

/// @brief Completion provider for command names (builtins and PATH executables).
class CommandCompleter: public CompletionProvider
{
  public:
    /// @brief Constructs a command completer.
    /// @param pathCommands Index of $PATH executables; must outlive this completer.
    /// @param env The environment to query for HOME (to shorten displayed paths).
    /// @param history The command history for recency-based scoring.
    /// @param builtins What it offers beside the programs, such as the built-in commands.
    /// @param builtinScore How likely one of these is meant, before the word so far and the history count.
    ///                     Programs have 50.
    CommandCompleter(PathCommandIndex const& pathCommands,
                     core::platform::ProcessEnvironment const& env,
                     History const& history,
                     std::vector<CompletionCandidate> builtins,
                     int builtinScore = 100);

    [[nodiscard]] std::vector<CompletionItem> complete(CompletionContext const& context) override;
    [[nodiscard]] bool canHandle(CompletionContextType type) const override;

    [[nodiscard]] int priority() const override { return 100; }

  private:
    PathCommandIndex const& _pathCommands;
    core::platform::ProcessEnvironment const& _env;
    History const& _history;
    std::vector<CompletionCandidate> _builtins;
    int _builtinScore;
};

} // namespace endo
