// SPDX-License-Identifier: Apache-2.0
#include <shell/completion/Completer.hpp>
#include <shell/ui/CoreVmLineLanguage.hpp>
#include <shell/ui/SyntaxHighlighter.hpp>
#include <shell/util/ShellQuoting.hpp>

#include <endo-language/builtins/BuiltinSignatures.hpp>
#include <endo-language/ide/DiagnosticsCollector.hpp>
#include <endo-language/ide/HoverProvider.hpp>

#include <algorithm>
#include <iterator>
#include <ranges>
#include <utility>

namespace endo
{

namespace
{
    /// @param severity How bad a mistake is, as the parser says it.
    /// @return The same for the prompt.
    [[nodiscard]] MistakeSeverity severityOf(DiagnosticSeverity severity) noexcept
    {
        switch (severity)
        {
            case DiagnosticSeverity::Error: return MistakeSeverity::Error;
            case DiagnosticSeverity::Warning: return MistakeSeverity::Warning;
            default: return MistakeSeverity::Note;
        }
    }
} // namespace

std::vector<core::tui::HighlightCategory> CoreVmLineLanguage::coloursOf(std::string_view text)
{
    // SyntaxHighlighter.hpp asserts that both enumerations have the same numbers.
    auto colours = std::vector<core::tui::HighlightCategory> {};
    std::ranges::transform(
        computeHighlightMap(text), std::back_inserter(colours), [](TokenCategory category) {
            return static_cast<core::tui::HighlightCategory>(category);
        });
    return colours;
}

std::vector<LineMistake> CoreVmLineLanguage::mistakesIn(std::string const& text)
{
    auto mistakes = std::vector<LineMistake> {};
    for (auto& found: collectDiagnostics(text, _knownNames))
        mistakes.push_back({
            .start = { .line = found.range.start.line, .character = found.range.start.character },
            .end = { .line = found.range.end.line, .character = found.range.end.character },
            .severity = severityOf(found.severity),
            .message = std::move(found.message),
            .suggestions = std::move(found.suggestions),
        });
    return mistakes;
}

std::optional<std::string> CoreVmLineLanguage::describe(std::string const& text, TextPlace place)
{
    auto const hover =
        computeHover(text, SourcePosition { .line = place.line, .character = place.character });
    return hover ? std::optional { hover->markdownText } : std::nullopt;
}

std::vector<core::tui::completer::CompletionItem> CoreVmLineLanguage::complete(std::string_view text,
                                                                               std::size_t cursor)
{
    return _completer ? _completer->complete(text, cursor)
                      : std::vector<core::tui::completer::CompletionItem> {};
}

std::optional<std::string> CoreVmLineLanguage::suggest(std::string_view text, std::size_t cursor)
{
    return _completer ? _completer->suggest(text, cursor) : std::nullopt;
}

std::string CoreVmLineLanguage::wordBefore(std::string_view text, std::size_t cursor)
{
    return Completer::analyzeContext(text, cursor).prefix;
}

EditedLine CoreVmLineLanguage::inserted(std::string_view text, std::size_t cursor, std::string_view candidate)
{
    auto const start = cursor - wordBefore(text, cursor).size();

    // Auto-quote so the inserted value stays a single shell token. A directory
    // candidate (trailing '/') is left with its quote open so the next TAB
    // continues completing inside the same quote; a final candidate closes it.
    auto line = std::string { text.substr(0, start) };
    line += quoteCompletionValue(candidate, start > 0 ? text[start - 1] : '\0');
    auto const end = line.size();
    line += text.substr(cursor);
    return { .text = std::move(line), .cursor = end };
}

std::set<std::string> const& CoreVmLineLanguage::builtinCommandNames() const
{
    static auto const names = userFacingBuiltins() | std::views::transform(&BuiltinInfo::name)
                              | std::ranges::to<std::set<std::string>>();
    return names;
}

std::vector<std::string> CoreVmLineLanguage::takeCompletionErrors()
{
    return _completer ? _completer->takeLastErrors() : std::vector<std::string> {};
}

} // namespace endo
