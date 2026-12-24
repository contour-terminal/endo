// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <ranges>

#include <frontend/syntax/HereDocument.hpp>
#include <frontend/syntax/PromptBlock.hpp>
#include <frontend/syntax/PromptRest.hpp>
#include <frontend/syntax/PromptText.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

namespace
{
    constexpr auto WithIf = std::string_view { "write it below the 'if', as a part of the same command" };

    constexpr auto BlockWords = std::to_array<BlockWord>({
        { .word = "and",
          .linesBehind = LinesBehind::Possible,
          .message = "'and' belongs to a 'let rec', and there is none in front of it",
          .hint = "write it below the 'let rec', as a part of the same command" },
        { .word = "do",
          .linesBehind = LinesBehind::None,
          .message = "'do' belongs to a 'for' or 'while', and there is none in front of it",
          .hint = "write it behind the 'for' or 'while'" },
        { .word = "done",
          .linesBehind = LinesBehind::None,
          .message = "'done' does not end a loop here",
          .hint = "leave it out: the body of a loop ends with its last indented line" },
        { .word = "elif",
          .linesBehind = LinesBehind::Possible,
          .message = "'elif' belongs to an 'if', and there is none in front of it",
          .hint = WithIf },
        { .word = "else",
          .linesBehind = LinesBehind::None,
          .message = "'else' belongs to an 'if', and there is none in front of it",
          .hint = WithIf },
        { .word = "fi",
          .linesBehind = LinesBehind::None,
          .message = "'fi' does not end an 'if' here",
          .hint = "leave it out: a branch ends with its last indented line" },
        { .word = "finally",
          .linesBehind = LinesBehind::None,
          .message = "'finally' belongs to a 'try', and there is none in front of it",
          .hint = "write it below the 'try', as a part of the same command" },
        { .word = "then",
          .linesBehind = LinesBehind::None,
          .message = "'then' belongs to an 'if', and there is none in front of it",
          .hint = "write it behind the condition of the 'if'" },
        { .word = "with",
          .linesBehind = LinesBehind::Possible,
          .message = "'with' belongs to a 'match' or 'try', and there is none in front of it",
          .hint = "write it with the 'match' or 'try', as a part of the same command" },
        { .word = "|", .linesBehind = LinesBehind::Possible, .message = {}, .hint = {} },
    });

    /// What closes a bracket.
    constexpr auto Closers = std::string_view { ")]}" };

    /// @return A line of a text, counted from 1.
    [[nodiscard]] std::string_view lineAt(std::string_view source, uint32_t number)
    {
        for ([[maybe_unused]] auto const skipped: std::views::iota(uint32_t { 1 }, number))
            source.remove_prefix(std::min(source.find('\n'), source.size() - 1) + 1);
        return source.substr(0, source.find('\n'));
    }
} // namespace

BlockWord const* findBlockWord(std::string_view line) noexcept
{
    auto const text = withoutBlanks(line);
    if (text.starts_with('|'))
        // `||` and `|>` go on with every part, not only with a construct.
        return text.substr(1).starts_with('|') || text.substr(1).starts_with('>')
                   ? nullptr
                   : findRow(BlockWords, std::string_view { "|" }, &BlockWord::word);
    return findRow(BlockWords, wordOf(text), &BlockWord::word);
}

bool canGoOn(std::string_view source, LinePart const& last)
{
    // The lines of a here-document say nothing about the block that their command stands in.
    auto const [number, line] = lastLineOfCode(source);
    if (!last.blockColumn || number == last.range.line)
        return false;
    if (withoutBlanks(line).empty())
        return false;
    if (widthOfIndentation(line) >= *last.blockColumn)
        return true;
    auto const* const word = findBlockWord(line);
    return word != nullptr && word->linesBehind == LinesBehind::Possible;
}

bool seemsToGoOn(std::string_view source,
                 SourceRange const& start,
                 std::string_view line,
                 WordScope const* refused)
{
    auto const text = withoutBlanks(line);
    if (widthOfIndentation(line) > widthOfIndentation(lineAt(source, start.line))
        || findBlockWord(line) != nullptr || text.starts_with('|') || text.starts_with("&&")
        || isOpenAtEnd(source, refused))
        return true;
    return source.contains('\n') && !text.empty() && Closers.contains(text.front());
}

} // namespace endo::frontend::syntax
