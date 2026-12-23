// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <iterator>
#include <ranges>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include <frontend/syntax/HereDocument.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/PromptText.hpp>
#include <frontend/syntax/PromptWords.hpp>

namespace endo::frontend::syntax
{

std::optional<std::pair<HereDelimiter, std::size_t>> readHereDelimiter(std::string_view rest,
                                                                       TabHandling tabs)
{
    if (rest.starts_with('"') || rest.starts_with('\''))
    {
        auto const end = rest.find(rest.front(), 1);
        if (end == std::string_view::npos || end == 1)
            return std::nullopt;
        return std::pair {
            HereDelimiter {
                .text = std::string { rest.substr(1, end - 1) },
                .expansion = HereExpansion::Literal,
                .tabs = tabs,
            },
            end + 1,
        };
    }
    auto const word = rest.substr(0, rest.find_first_of(" \t\r;|&<>()\"'"));
    if (word.empty() || word.find_first_of("\\$`") != std::string_view::npos)
        return std::nullopt;
    return std::pair {
        HereDelimiter { .text = std::string { word }, .expansion = HereExpansion::Expanded, .tabs = tabs },
        word.size(),
    };
}

namespace
{
    [[nodiscard]] std::vector<std::string_view> linesOf(std::string_view text)
    {
        auto result = std::vector<std::string_view> {};
        for (auto const part: text | std::views::split('\n'))
            result.emplace_back(part);
        return result;
    }

    [[nodiscard]] std::string_view withoutReturn(std::string_view line) noexcept
    {
        return line.substr(0, line.size() - (line.ends_with('\r') ? 1 : 0));
    }

    /// @return The index of the line behind the one with the end word of a here-document whose text starts in
    ///         the line `body`; the number of lines if the word does not come.
    [[nodiscard]] std::size_t lineBehindHereText(std::span<std::string_view const> lines,
                                                 std::size_t body,
                                                 HereDelimiter const& delimiter)
    {
        for (auto const index: std::views::iota(std::min(body, lines.size()), lines.size()))
        {
            auto text = withoutReturn(lines[index]);
            if (delimiter.tabs == TabHandling::Remove)
                text.remove_prefix(std::min(text.find_first_not_of('\t'), text.size()));
            auto const isJoined = delimiter.expansion == HereExpansion::Expanded && index > body
                                  && joinsNextLine(withoutReturn(lines[index - 1]));
            if (!isJoined && text == delimiter.text)
                return index + 1;
        }
        return lines.size();
    }

    /// A line of code, which goes on behind each `\`.
    struct LogicalLine
    {
        std::string text;    ///< The lines without the `\`.
        std::size_t next {}; ///< The index of the line behind it.
    };

    /// @return The line of code that starts in the line `first`.
    [[nodiscard]] LogicalLine logicalLineAt(std::span<std::string_view const> lines, std::size_t first)
    {
        auto result = LogicalLine { .text = std::string { withoutReturn(lines[first]) }, .next = first + 1 };
        while (result.next < lines.size() && isContinuedBelow(result.text))
        {
            result.text.pop_back();
            result.text += withoutReturn(lines[result.next]);
            ++result.next;
        }
        return result;
    }
} // namespace

SourceLine lastLineOfCode(std::string_view source)
{
    auto const lines = linesOf(source);
    auto last = std::size_t { 0 };
    auto next = std::size_t { 0 };
    while (next < lines.size())
    {
        auto const logical = logicalLineAt(lines, next);
        last = logical.next - 1;
        next = logical.next;
        for (auto const& delimiter: hereDelimitersIn(logical.text))
            next = lineBehindHereText(lines, next, delimiter);
    }
    return { .number = static_cast<uint32_t>(last + 1), .text = lines.empty() ? source : lines[last] };
}

std::string withoutHereTexts(std::string_view source,
                             std::string_view read,
                             uint32_t line,
                             std::size_t offset)
{
    auto const lines = linesOf(source);
    auto const readLines = linesOf(read);
    auto isTaken = std::vector<bool>(lines.size());
    auto next = std::size_t { 0 };
    auto start = std::size_t { 0 }; // of the line `next`, in bytes
    auto const advanceTo = [&](std::size_t index) {
        for (; next < index; ++next)
            start += lines[next].size() + 1;
    };
    while (next < lines.size() && next < line)
    {
        auto const first = start;
        auto const logical = logicalLineAt(lines, next);
        advanceTo(logical.next);
        // Of the line with the place, only what stands in front of it counts.
        auto const front =
            next >= line ? source.substr(first, offset - first) : std::string_view { logical.text };
        for (auto const& delimiter: hereDelimitersIn(front))
        {
            auto const end = lineBehindHereText(lines, next, delimiter);
            for (auto const index:
                 std::views::iota(std::max<std::size_t>(next, line), std::max<std::size_t>(end, line)))
                isTaken[index] = true;
            advanceTo(end);
        }
    }
    auto result = std::string {};
    result.reserve(read.size());
    for (auto const index: std::views::iota(std::size_t { 0 }, lines.size()))
    {
        if (index > 0)
            result += '\n';
        result += isTaken[index] ? TakenLine : readLines[index];
    }
    return result;
}

std::optional<std::size_t> hereTextsLength(std::string_view below, std::span<HereDelimiter const> delimiters)
{
    auto const lines = linesOf(below);
    auto next = std::size_t { 0 };
    for (auto const& delimiter: delimiters)
        next = lineBehindHereText(lines, next, delimiter);
    if (next >= lines.size())
        return std::nullopt;
    return static_cast<std::size_t>(lines[next].data() - below.data());
}

std::vector<HereDelimiter> hereDelimitersIn(std::string_view line)
{
    auto delimiters = std::vector<HereDelimiter> {};
    while (true)
    {
        // A comment ends what the line says.
        auto const found = findOutside(line, [](std::string_view rest) {
            return rest.starts_with("<<") || rest.starts_with(" #") || rest.starts_with("\t#");
        });
        if (found >= line.size() || line[found] != '<')
            return delimiters;
        line.remove_prefix(found);
        if (line.starts_with("<<<"))
        {
            line.remove_prefix(3);
            continue;
        }
        auto const tabs = line.starts_with("<<-") ? TabHandling::Remove : TabHandling::Keep;
        line = withoutBlanks(line.substr(tabs == TabHandling::Remove ? 3 : 2));
        if (auto delimiter = readHereDelimiter(line, tabs))
        {
            line.remove_prefix(delimiter->second);
            delimiters.push_back(std::move(delimiter->first));
        }
    }
}

/// Reads `<<EOF` with its lines, or `<<< word`. The current token is the operator. The result has the text as
/// its target until takeHereInput() moves it to the command.
Redirect Parser::parseHereRedirect()
{
    auto const operation = peek();
    auto const start = operation.range;
    take();
    auto value = operation.kind == Token::LessLessLess
                     ? parseHereString()
                     : parseHereDocument(operation.kind == Token::LessLessDash ? TabHandling::Remove
                                                                               : TabHandling::Keep);
    auto const range = spanFrom(start);
    // What the command reads is named by the operator and its word, not by the lines of the text.
    value->range = range;
    return { .kind = RedirectKind::HereText,
             .range = range,
             .target = CommandArgument {
                 .kind = ArgumentKind::Value, .range = range, .parts = {}, .value = std::move(value) } };
}

/// Reads the word behind `<<<` and gives it with a line break.
ExprPtr Parser::parseHereString()
{
    if (isBoundary(peek()) || at(Token::EndOfInput))
        failIncurably("a word after '<<<'");
    if (at(Token::Identifier) && peek().text.starts_with("..."))
        fail(peek().range, "'<<<' takes one word", "write <<< (join \"\\n\" list)");
    if (_failed)
        return errorExpr();
    auto argument = parseCommandArgument(CommandPart::Target);
    if (_failed)
        return errorExpr();
    // Patterns are no patterns here, so such a word is one text.
    auto const isPlain =
        argument.kind == ArgumentKind::Word && std::ranges::none_of(argument.parts, [](WordPart const& part) {
            return part.value || part.kind == WordPartKind::Home;
        });
    if (isPlain)
    {
        auto text = std::string {};
        for (auto const& part: argument.parts)
            text += part.text;
        return make<Expr>(argument.range, StringLit { .value = text + '\n' });
    }
    auto word = makeText(std::move(argument));
    auto const range = word->range;
    if (auto* const literal = std::get_if<StringLit>(&word->node))
    {
        literal->value += '\n';
        return word;
    }
    auto parts = std::vector<ExprPtr> {};
    parts.push_back(std::move(word));
    parts.push_back(make<Expr>(range, StringLit { .value = "\n" }));
    return make<Expr>(range, Interpolation { .parts = std::move(parts) });
}

/// Reads the delimiter behind `<<` and takes the lines of the text out of the source.
ExprPtr Parser::parseHereDocument(TabHandling tabs)
{
    auto const found =
        isBoundary(peek()) ? std::nullopt : readHereDelimiter(_cursor.restOfLine(peek().range), tabs);
    if (!found)
    {
        fail(peek().range, "expected a word that ends the here-document", "write <<EOF, or <<'EOF'");
        return errorExpr();
    }
    auto const& delimiter = found->first;
    auto const range = peek().range;
    if (at(Token::DblQuoteStart))
    {
        if (!_cursor.takeQuoted(ReadMode::Command))
            failUnclosedString(range);
        else
            readFirst();
    }
    else
    {
        take();
    }
    if (_failed)
        return errorExpr();
    auto const raw = _cursor.takeHereDocument(delimiter);
    if (!raw)
    {
        // More lines can bring the end, so this is no mistake yet.
        _isIncomplete = true;
        fail(range,
             "the here-document is not closed",
             std::format("write a line with only {}", delimiter.text));
        return errorExpr();
    }
    readFirst();
    auto value = delimiter.expansion == HereExpansion::Literal
                     ? make<Expr>(raw->range, StringLit { .value = raw->text })
                     : expandText(*raw, ExpansionPlace::HereDocument);
    _cursor.dropHereDocument();
    readFirst();
    return value;
}

/// Moves the text of a here-document or here-string of a command to its input, and fails if it cannot have
/// one there.
void Parser::takeHereInput(CommandExpr& command)
{
    auto const isHere = [](Redirect const& redirect) {
        return redirect.kind == RedirectKind::HereText;
    };
    for (auto& stage: command.stages)
    {
        auto* const program = std::get_if<ProgramStage>(&stage);
        if (program == nullptr)
            continue;
        auto& redirects = program->redirects;
        auto const found = std::ranges::find_if(redirects, isHere);
        if (found == redirects.end())
            continue;
        if (&stage != &command.stages.front())
            fail(found->range,
                 "only the first command of a pipeline can have a here-document or here-string",
                 "move it to the first command");
        else if (std::ranges::count_if(redirects, isHere) > 1)
            fail(std::ranges::find_if(std::next(found), redirects.end(), isHere)->range,
                 "a command can have only one here-document or here-string",
                 "join the texts");
        else if (auto const file = std::ranges::find(redirects, RedirectKind::Input, &Redirect::kind);
                 file != redirects.end())
            fail(found->range,
                 "a command cannot read a file and a here-document or here-string",
                 "remove one of the two");
        command.input = std::move(found->target->value);
        redirects.erase(found);
    }
}

} // namespace endo::frontend::syntax
