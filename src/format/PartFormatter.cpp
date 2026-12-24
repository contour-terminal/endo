// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <ranges>
#include <utility>

#include <format/PartFormatter.hpp>
#include <format/StrictFormatter.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/TokenCursor.hpp>

namespace endo::format
{

using frontend::SourceLines;
using frontend::SourcePosition;
using frontend::SourceRange;
using frontend::TextEdit;
namespace syntax = frontend::syntax;

namespace
{
    constexpr auto Blanks = std::string_view { " \t" };

    [[nodiscard]] std::string_view textBetween(SourceLines const& lines,
                                               SourcePosition start,
                                               SourcePosition end)
    {
        auto const from = lines.offsetOf(start);
        return std::string_view { lines.source() }.substr(from, lines.offsetOf(end) - from);
    }

    /// @return The blanks at the start of a line.
    [[nodiscard]] std::string_view indentOf(std::string_view line)
    {
        return line.substr(0, std::min(line.find_first_not_of(Blanks), line.size()));
    }

    // {{{ Typing

    /// What a line ends with if a block starts below it.
    constexpr auto Openers = std::to_array<std::string_view>(
        { "=", "->", "then", "else", "do", "try", "finally", "lazy", "{", "(", "[" });

    /// The words behind which arms stand, at the same column as the word.
    constexpr auto ArmStarts = std::to_array<std::string_view>({ "match", "try" });

    /// @return Whether a text ends with a word or sign that is not only the end of a longer one.
    [[nodiscard]] bool endsWith(std::string_view text, std::string_view end)
    {
        if (!text.ends_with(end))
            return false;
        auto const front = text.substr(0, text.size() - end.size());
        if (front.empty())
            return true;
        auto const before = static_cast<unsigned char>(front.back());
        if (end == "=")
            return !std::string_view { "=<>!" }.contains(front.back());
        return !syntax::isNameText(end) || !syntax::isNameCharacter(before);
    }

    [[nodiscard]] bool startsWithWord(std::string_view text, std::string_view word)
    {
        return text == word || (text.starts_with(word) && Blanks.contains(text[word.size()]));
    }

    /// @return A line without a comment at its end, and without the blanks there.
    [[nodiscard]] std::string_view codeOf(SourceLines const& lines, syntax::File const& file, uint32_t line)
    {
        auto text = lines.line(line);
        for (auto const& comment: file.comments)
            if (comment.range.line == line && comment.range.endLine >= line)
                text = text.substr(
                    0,
                    std::min(
                        text.size(),
                        textBetween(lines, { .line = line, .column = 1 }, frontend::startOf(comment.range))
                            .size()));
        return text.substr(0, text.find_last_not_of(Blanks) + 1);
    }

    /// @return The change that gives a line another indentation; nothing if it has that already.
    /// @param end Where the present indentation ends.
    [[nodiscard]] std::optional<TextEdit> indented(SourceLines const& lines,
                                                   SourcePosition end,
                                                   std::string indent)
    {
        auto const start = SourcePosition { .line = end.line, .column = 1 };
        if (textBetween(lines, start, end) == indent)
            return std::nullopt;
        return TextEdit {
            .range = { .line = end.line, .column = 1, .endLine = end.line, .endColumn = end.column },
            .text = std::move(indent)
        };
    }

    // }}}
} // namespace

std::expected<std::optional<TextEdit>, std::string> formatPart(SourceLines const& lines,
                                                               std::string_view fileName,
                                                               LineSpan span,
                                                               FormatConfig const& config)
{
    auto const formatted = formatStrict(lines.source(), fileName, config);
    if (!formatted)
        return std::unexpected { formatted.error() };
    auto diagnostics = frontend::Diagnostics { std::string { fileName } };
    auto const newLines = SourceLines { formatted->text };
    auto const file = syntax::parse(lines.source(), std::string { fileName }, diagnostics);
    auto const newFile = syntax::parse(formatted->text, std::string { fileName }, diagnostics);
    auto const& old = file.statements;
    // The formatter has compared the trees, so the statements are the same ones.
    if (old.size() != newFile.statements.size())
        return std::nullopt;

    auto const isTouched = [&](syntax::StmtPtr const& statement) {
        return statement->range.line <= span.last && span.first <= statement->range.endLine;
    };
    auto first = static_cast<std::size_t>(std::ranges::find_if(old, isTouched) - old.begin());
    if (first == old.size())
        return std::nullopt;
    auto last = first;
    while (last + 1 < old.size() && isTouched(old[last + 1]))
        ++last;
    // Statements on one line belong together, since the formatter can put them on several.
    auto const isOnLineOf = [&](std::size_t left) {
        return old[left]->range.endLine == old[left + 1]->range.line;
    };
    while (first > 0 && isOnLineOf(first - 1))
        --first;
    while (last + 1 < old.size() && isOnLineOf(last))
        ++last;

    auto const start = frontend::startOf(old[first]->range);
    auto const end = frontend::endOf(old[last]->range);
    auto const text = textBetween(newLines,
                                  frontend::startOf(newFile.statements[first]->range),
                                  frontend::endOf(newFile.statements[last]->range));
    if (text == textBetween(lines, start, end))
        return std::nullopt;
    return TextEdit {
        .range = { .line = start.line, .column = start.column, .endLine = end.line, .endColumn = end.column },
        .text = std::string { text }
    };
}

std::optional<TextEdit> indentNewLine(SourceLines const& lines,
                                      syntax::File const& file,
                                      SourcePosition position,
                                      FormatConfig const& config)
{
    if (position.line < 2)
        return std::nullopt;
    auto const isInside = [&](syntax::Comment const& comment) {
        return frontend::startOf(comment.range) < position && position < frontend::endOf(comment.range);
    };
    if (std::ranges::any_of(file.comments, isInside))
        return std::nullopt;
    auto const code = codeOf(lines, file, position.line - 1);
    auto const indent = indentOf(lines.line(position.line - 1));
    if (code.size() <= indent.size())
        return std::nullopt;
    auto const opens =
        std::ranges::any_of(Openers, [&](std::string_view each) { return endsWith(code, each); });
    auto result = std::string { indent };
    if (opens)
        result += config.indentString();
    return indented(lines, position, std::move(result));
}

std::optional<TextEdit> alignArm(SourceLines const& lines, SourcePosition position)
{
    if (position.column < 2)
        return std::nullopt;
    auto const bar = SourcePosition { .line = position.line, .column = position.column - 1 };
    auto const line = lines.line(position.line);
    // Behind other code, it is no arm, or one whose place is chosen already.
    if (indentOf(line).size() != textBetween(lines, { .line = bar.line, .column = 1 }, bar).size()
        || !line.substr(indentOf(line).size()).starts_with('|'))
        return std::nullopt;
    for (auto const above: std::views::iota(uint32_t { 1 }, position.line) | std::views::reverse)
    {
        auto const text = lines.line(above);
        auto const indent = indentOf(text);
        auto const code = text.substr(indent.size());
        if (code.empty())
            continue;
        auto const isStart =
            std::ranges::any_of(ArmStarts, [&](std::string_view each) { return startsWithWord(code, each); });
        if (code.starts_with('|') || isStart)
            return indented(lines, bar, std::string { indent });
        // A statement of the top level that has no arms.
        if (indent.empty())
            return std::nullopt;
    }
    return std::nullopt;
}

} // namespace endo::format
