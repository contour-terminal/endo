// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <optional>
#include <ranges>
#include <string>
#include <utility>

#include <frontend/syntax/CommandWord.hpp>
#include <frontend/syntax/HereDocument.hpp>
#include <frontend/syntax/PromptText.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// The operators that can stand between two operands, longer ones in front of those that they start with.
    constexpr auto Operators = std::to_array<std::string_view>({
        "**", "==", "!=", "<>", "<=", ">=", "<<", ">>", "::", "..", "|>",
        "?|", "&&", "||", "+",  "-",  "*",  "/",  "%",  "@",  "<",  ">",
    });

    /// The characters that start a pattern or a list of words, unless they are in quotes.
    constexpr auto PatternStarts = std::string_view { "*?[{" };

    /// @return The number of bytes at the start of a text that all are of a kind.
    template <typename Predicate>
    [[nodiscard]] std::size_t countStart(std::string_view text, Predicate const& isOfKind)
    {
        return static_cast<std::size_t>(
            std::ranges::distance(text.begin(), std::ranges::find_if_not(text, isOfKind)));
    }
} // namespace

std::string_view withoutBlanks(std::string_view text) noexcept
{
    text.remove_prefix(std::min(text.find_first_not_of(Blanks), text.size()));
    return text;
}

uint32_t widthOfIndentation(std::string_view line) noexcept
{
    constexpr auto TabWidth = uint32_t { 4 };
    auto width = uint32_t { 0 };
    for (auto const character: line.substr(0, line.find_first_not_of(" \t")))
        width = character == '\t' ? ((width / TabWidth) + 1) * TabWidth : width + 1;
    return width;
}

std::string_view withoutBlanksBehind(std::string_view text) noexcept
{
    return text.substr(0, text.find_last_not_of(Blanks) + 1);
}

bool startsWithBlank(std::string_view text) noexcept
{
    return text.empty() || Blanks.contains(text.front());
}

std::string_view simpleName(std::string_view text) noexcept
{
    if (text.empty() || isDigit(text.front()))
        return {};
    return text.substr(0, countStart(text, isNameByte));
}

std::string_view dottedName(std::string_view text) noexcept
{
    auto length = simpleName(text).size();
    while (length > 0 && text.substr(length).starts_with('.'))
    {
        auto const next = simpleName(text.substr(length + 1));
        if (next.empty())
            break;
        length += 1 + next.size();
    }
    return text.substr(0, length);
}

std::string_view wordOf(std::string_view text) noexcept
{
    return text.substr(0, text.find_first_of(WordEnds));
}

std::string_view replacedAtStart(std::string_view text) noexcept
{
    if (text.starts_with('`'))
        return text.substr(0, 1);
    if (!text.starts_with('$') || text.size() == 1)
        return {};
    if (auto const name = simpleName(text.substr(1)); !name.empty())
        return text.substr(0, name.size() + 1);
    auto const isSpecial = std::string_view { "{(?@*#!$-0123456789" }.contains(text[1]);
    return text.substr(0, isSpecial ? 2 : 0);
}

std::string_view variableName(std::string_view text) noexcept
{
    if (text.empty() || isDigit(text.front()))
        return {};
    return text.substr(0, countStart(text, [](char character) {
                           return isLetter(character) || isDigit(character) || character == '_';
                       }));
}

std::optional<std::size_t> substitutionLength(std::string_view text)
{
    constexpr auto Start = std::string_view { "$(" };
    if (!text.starts_with(Start))
        return std::nullopt;
    auto const inside = text.substr(Start.size());
    auto const length = findOutside(inside, [](std::string_view rest) { return rest.starts_with(')'); });
    return length < inside.size() ? std::optional { Start.size() + length + 1 } : std::nullopt;
}

std::string_view operatorOf(std::string_view text) noexcept
{
    auto const* const row =
        findRowIf(Operators, [&](std::string_view candidate) { return text.starts_with(candidate); });
    return row == nullptr ? std::string_view {} : *row;
}

std::string_view operatorBeforeBlank(std::string_view text) noexcept
{
    auto const found = operatorOf(text);
    return startsWithBlank(text.substr(found.size())) ? found : std::string_view {};
}

bool isContinuedBelow(std::string_view text) noexcept
{
    auto const count = text.size() - (text.find_last_not_of('\\') + 1);
    auto const blank = text.find_last_of(Blanks);
    auto const word = text.substr(blank == std::string_view::npos ? 0 : blank + 1);
    return count % 2 == 1 && hasEscapes(word, WordPosition::Start, Dialect::Prompt);
}

bool startsLineComment(std::string_view text) noexcept
{
    constexpr auto Slashes = std::string_view { "//" };
    if (text.starts_with('#'))
        return true;
    if (!text.starts_with(Slashes))
        return false;
    auto const behind = text.substr(Slashes.size());
    return startsWithBlank(behind) || behind.front() == '\n';
}

bool endsPart(std::string_view text) noexcept
{
    return text.empty() || text.starts_with(';') || text.starts_with('#') || text.starts_with("&&")
           || text.starts_with("||");
}

bool startsWithString(std::string_view text) noexcept
{
    return text.starts_with('"') || text.starts_with('\'') || text.starts_with("$\"");
}

namespace
{
    /// Reads `<<<`, or `<<` or `<<-` with the end word behind it, which is added to the delimiters.
    /// @return How many bytes it takes.
    [[nodiscard]] std::size_t hereOperatorLength(std::string_view text,
                                                 std::vector<HereDelimiter>& delimiters)
    {
        if (text.starts_with("<<<"))
            return 3;
        auto const tabs = text.starts_with("<<-") ? TabHandling::Remove : TabHandling::Keep;
        auto const operation = std::size_t { tabs == TabHandling::Remove ? 3U : 2U };
        auto const word = std::min(text.find_first_not_of(" \t", operation), text.size());
        auto const rest = text.substr(word);
        auto delimiter = readHereDelimiter(rest.substr(0, rest.find('\n')), tabs);
        if (!delimiter)
            return operation;
        delimiters.push_back(std::move(delimiter->first));
        return word + delimiter->second;
    }
} // namespace

std::optional<std::size_t> quotedLength(std::string_view text)
{
    constexpr auto Substitution = std::string_view { "$(" };
    // What closes the strings and parentheses that are open.
    auto closers = std::string { '"' };
    auto position = std::size_t { 0 };
    // Of the here-documents of the line in a `$(…)`: their lines are text, whatever stands in them.
    auto delimiters = std::vector<HereDelimiter> {};
    while (position < text.size())
    {
        auto const character = text[position];
        auto const closer = closers.back();
        if (character == '\n' && !delimiters.empty())
        {
            auto const length = hereTextsLength(text.substr(position + 1), delimiters);
            if (!length)
                return std::nullopt;
            delimiters.clear();
            position += 1 + *length;
            continue;
        }
        if (closer == ')' && text.substr(position).starts_with("<<"))
        {
            position += hereOperatorLength(text.substr(position), delimiters);
            continue;
        }
        if (character == closer)
        {
            closers.pop_back();
            if (closers.empty())
                return position;
        }
        else if (character == '\\' && closer != '\'')
        {
            ++position;
        }
        else if (closer == '"' && text.substr(position).starts_with(Substitution))
        {
            closers += ')';
            ++position;
        }
        else if (closer == ')' && std::string_view { "(\"'" }.contains(character))
        {
            closers += character == '(' ? ')' : character;
        }
        ++position;
    }
    return std::nullopt;
}

std::size_t stringLength(std::string_view text)
{
    if (text.starts_with('"'))
    {
        constexpr auto Quotes = std::size_t { 2 };
        auto const length = quotedLength(text.substr(1));
        return length ? *length + Quotes : text.size();
    }
    auto length = std::size_t { text.starts_with('$') ? 2U : 1U };
    auto const quote = text[length - 1];
    while (length < text.size() && text[length] != quote)
        length += text[length] == '\\' && quote == '"' ? 2 : 1;
    return std::min(length + 1, text.size());
}

std::string_view partOf(std::string_view text)
{
    auto const length = findOutside(text, [&](std::string_view rest) {
        auto const position = text.size() - rest.size();
        auto const isInWord = position > 0 && !Blanks.contains(text[position - 1]);
        return endsPart(rest) && !(rest.front() == '#' && isInWord);
    });
    return withoutBlanksBehind(text.substr(0, length));
}

std::string_view stageOf(std::string_view text)
{
    auto const part = partOf(text);
    auto const stage = part.substr(0, findOutside(part, [](auto rest) { return rest.starts_with('|'); }));
    return withoutBlanksBehind(stage);
}

std::size_t numberLength(std::string_view text)
{
    if (text.empty() || !isDigit(text.front()))
        return 0;
    auto length = countStart(text, isNameByte);
    constexpr auto Bases = std::to_array<std::pair<std::string_view, std::string_view>>({
        { "0x", "0123456789abcdefABCDEF" },
        { "0o", "01234567" },
        { "0b", "01" },
    });
    for (auto const& [prefix, allowed]: Bases)
        if (length > prefix.size() && text.starts_with(prefix)
            && text.substr(prefix.size(), length - prefix.size()).find_first_not_of(allowed)
                   == std::string_view::npos)
            return length;

    auto end = countStart(text, isDigit);
    if (text.substr(end).starts_with('.') && countStart(text.substr(end + 1), isDigit) > 0)
    {
        end += 1 + countStart(text.substr(end + 1), isDigit);
        length = end + countStart(text.substr(end), isNameByte);
    }
    if (auto const rest = text.substr(end); rest.starts_with('e') || rest.starts_with('E'))
    {
        auto const sign = std::size_t { rest.substr(1).starts_with('-') || rest.substr(1).starts_with('+') };
        if (auto const exponent = countStart(rest.substr(1 + sign), isDigit); exponent > 0)
        {
            end += 1 + sign + exponent;
            length = end + countStart(text.substr(end), isNameByte);
        }
    }
    auto const unit = text.substr(end, length - end);
    return unit.empty() || findRow(UnitInfos, unit, &UnitInfo::name) != nullptr ? length : 0;
}

bool isOneText(std::string_view operand)
{
    if (operand.starts_with("$(") || operand.starts_with("..."))
        return false;
    if (operand.starts_with('$') && !startsWithString(operand))
    {
        auto const end = operand.starts_with("${") ? operand.find('}') : simpleName(operand.substr(1)).size();
        operand.remove_prefix(std::min(end, operand.size() - 1) + 1);
        if (operand.empty())
            return false;
    }
    auto const pattern = findOutside(operand, [&](std::string_view rest) {
        auto const position = operand.size() - rest.size();
        auto const isVariable = rest.front() == '{' && position > 0 && operand[position - 1] == '$';
        return PatternStarts.contains(rest.front()) && !isVariable;
    });
    return pattern == operand.size();
}

} // namespace endo::frontend::syntax
