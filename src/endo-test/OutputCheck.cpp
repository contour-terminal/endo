// SPDX-License-Identifier: Apache-2.0
#include "OutputCheck.hpp"

#include <format>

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
