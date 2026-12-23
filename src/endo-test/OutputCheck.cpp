// SPDX-License-Identifier: Apache-2.0
#include "OutputCheck.hpp"

#include <cctype>
#include <cstddef>
#include <format>
#include <ranges>

namespace endo::test
{

std::string joinExpectedOutput(std::vector<std::string> const& lines)
{
    auto result = std::string {};
    for (auto const& line: lines)
    {
        if (&line != &lines.front())
            result += '\n';
        result += line;
    }
    return result;
}

std::string escapeForDisplay(std::string_view s)
{
    std::string result;
    result.reserve(s.size());
    for (auto c: s)
    {
        if (c == '\n')
            result += "\\n";
        else if (c == '\t')
            result += "\\t";
        else if (c == '\r')
            result += "\\r";
        else
            result += c;
    }
    return result;
}

std::string rewriteUnderscoreTokens(std::string_view expr, std::string_view replacement)
{
    auto const isPartOfName = [&](std::size_t position) {
        if (position >= expr.size())
            return false;
        auto const character = static_cast<unsigned char>(expr[position]);
        return std::isalnum(character) != 0 || character == '_';
    };

    auto result = std::string {};
    auto quote = '\0'; // What ends the string literal around the character; 0 outside of one.
    auto isEscaped = false;
    for (auto const [position, character]: std::views::zip(std::views::iota(std::size_t { 0 }), expr))
    {
        auto const isToken = quote == '\0' && character == '_' && !isPartOfName(position + 1)
                             && (position == 0 || !isPartOfName(position - 1));
        if (isToken)
            result += replacement;
        else
            result += character;

        if (isEscaped)
            isEscaped = false;
        else if (quote != '\0' && character == '\\')
            isEscaped = true;
        else if (character == quote)
            quote = '\0';
        else if (quote == '\0' && (character == '"' || character == '\''))
            quote = character;
    }
    return result;
}

std::optional<std::string> outputMismatch(TestFile const& testFile, std::string_view output)
{
    if (testFile.expectedOutput.empty())
        return std::nullopt;
    auto const expected = joinExpectedOutput(testFile.expectedOutput);
    if (rtrimNewlines(output) == rtrimNewlines(expected))
        return std::nullopt;
    return std::format("Output mismatch:\n        Expected: \"{}\"\n        Actual:   \"{}\"",
                       escapeForDisplay(rtrimNewlines(expected)),
                       escapeForDisplay(rtrimNewlines(output)));
}

} // namespace endo::test
