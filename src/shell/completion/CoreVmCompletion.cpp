// SPDX-License-Identifier: Apache-2.0
#include <shell/completion/CompletionAdapter.hpp>
#include <shell/completion/CoreVmCompletion.hpp>
#include <shell/completion/FSharpCompleter.hpp>
#include <shell/completion/LetBindingCompleter.hpp>

#include <endo-language/ide/CompletionCandidates.hpp>

#include <vector>

namespace endo
{

namespace
{
    /// @brief Completes the values of properties such as `shell_prompt_preset`, which look like commands.
    class PropertyValueCompleter final: public CompletionProvider
    {
      public:
        [[nodiscard]] std::vector<CompletionItem> complete(CompletionContext const& context) override
        {
            if (!context.command.has_value())
                return {};
            return applyFuzzyScoring(
                builtinArgumentCandidates(*context.command, context.prefix), context.prefix, 80);
        }

        [[nodiscard]] bool canHandle(CompletionContextType type) const override
        {
            return type == CompletionContextType::Argument;
        }

        [[nodiscard]] int priority() const override { return 92; }
    };
} // namespace

std::unique_ptr<Completer> createCoreVmCompleter(core::platform::ProcessEnvironment const& env,
                                                 core::platform::WorkingDirectory const& workingDirectory,
                                                 History const& history,
                                                 FSharpPersistentState const& state,
                                                 core::platform::FileSystem const& fs)
{
    auto completer =
        std::make_unique<Completer>(env,
                                    workingDirectory,
                                    history,
                                    fs,
                                    CommandKnowledge { .names = builtinCandidates(),
                                                       .takesNoFiles = isBuiltinWithArgumentCompletion,
                                                       .language = commands::Availability::Everywhere });
    completer->addProvider(std::make_unique<FSharpCompleter>(state));
    completer->addProvider(std::make_unique<PropertyValueCompleter>());
    completer->addProvider(std::make_unique<LetBindingCompleter>(state));
    return completer;
}

} // namespace endo
