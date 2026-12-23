// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/ui/LineLanguage.hpp>

#include <set>
#include <string>
#include <utility>

namespace endo
{

class Completer;

/// @brief The language of the prompt while CoreVM runs it. Goes with CoreVM.
class CoreVmLineLanguage final: public LineLanguage
{
  public:
    /// @brief Sets what completes. The shell makes it after the prompt, so it cannot come with the
    /// constructor.
    /// @param completer What completes; must outlive its use here. Null for none.
    void setCompleter(Completer* completer) noexcept { _completer = completer; }

    /// @brief Sets the names that earlier commands have defined, which change with each command. The prompt
    /// has to be told, see PromptComponent::languageChanged().
    /// @param names The names.
    void setKnownNames(std::set<std::string> names) { _knownNames = std::move(names); }

    [[nodiscard]] std::vector<core::tui::HighlightCategory> coloursOf(std::string_view text) override;
    [[nodiscard]] std::vector<LineMistake> mistakesIn(std::string const& text) override;

    /// Enter always runs the line.
    [[nodiscard]] bool isIncomplete(std::string const& /*text*/) override { return false; }

    [[nodiscard]] std::optional<std::string> describe(std::string const& text, TextPlace place) override;

    [[nodiscard]] bool canComplete() const override { return _completer != nullptr; }

    [[nodiscard]] std::vector<core::tui::completer::CompletionItem> complete(std::string_view text,
                                                                             std::size_t cursor) override;
    [[nodiscard]] std::optional<std::string> suggest(std::string_view text, std::size_t cursor) override;
    [[nodiscard]] std::string wordBefore(std::string_view text, std::size_t cursor) override;
    [[nodiscard]] EditedLine inserted(std::string_view text,
                                      std::size_t cursor,
                                      std::string_view candidate) override;
    [[nodiscard]] std::set<std::string> const& builtinCommandNames() const override;
    [[nodiscard]] std::vector<std::string> takeCompletionErrors() override;

  private:
    Completer* _completer = nullptr;   ///< What completes; null for none.
    std::set<std::string> _knownNames; ///< The names that earlier commands have defined.
};

} // namespace endo
