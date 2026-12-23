// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/completion/CompletionProvider.hpp>

#include <vector>

namespace endo
{

/// @brief Completes the arguments of `bind`: options, keys and actions.
class BuiltinArgumentCompleter: public CompletionProvider
{
  public:
    [[nodiscard]] std::vector<CompletionItem> complete(CompletionContext const& context) override;
    [[nodiscard]] bool canHandle(CompletionContextType type) const override;

    [[nodiscard]] int priority() const override { return 92; }

    [[nodiscard]] bool isExclusiveFor(CompletionContext const& context) const override;
};

} // namespace endo
