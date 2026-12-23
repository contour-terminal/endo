// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/completion/CompletionProvider.hpp>
#include <shell/completion/PathCommandIndex.hpp>
#include <shell/history/History.hpp>

#include <core/platform/ProcessEnvironment.hpp>

#include <string>
#include <vector>

namespace endo
{

/// @brief Whether CommandCompleter offers the built-in commands.
enum class BuiltinNames : uint8_t
{
    Omitted, ///< Someone else does.
    Shown,   ///< Those of the CoreVM front end.
};

/// @brief Completion provider for command names (builtins and PATH executables).
class CommandCompleter: public CompletionProvider
{
  public:
    /// @brief Constructs a command completer.
    /// @param pathCommands Index of $PATH executables; must outlive this completer.
    /// @param env The environment to query for HOME (to shorten displayed paths).
    /// @param history The command history for recency-based scoring.
    /// @param builtinNames Whether it offers the built-in commands beside the programs.
    CommandCompleter(PathCommandIndex const& pathCommands,
                     core::platform::ProcessEnvironment const& env,
                     History const& history,
                     BuiltinNames builtinNames = BuiltinNames::Shown);

    [[nodiscard]] std::vector<CompletionItem> complete(CompletionContext const& context) override;
    [[nodiscard]] bool canHandle(CompletionContextType type) const override;

    [[nodiscard]] int priority() const override { return 100; }

  private:
    PathCommandIndex const& _pathCommands;
    core::platform::ProcessEnvironment const& _env;
    History const& _history;
    BuiltinNames _builtinNames;
};

} // namespace endo
