// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "TestFileParser.hpp"

namespace endo::test
{

/// Joins expected output lines with newlines as separator (not terminator).
/// Trailing newlines are normalized during comparison, so a trailing empty
/// `# expect:` line is accepted but not required for `println` output.
/// @param lines The lines.
/// @return The text.
[[nodiscard]] std::string joinExpectedOutput(std::vector<std::string> const& lines);

/// Strips trailing newline characters from a string view.
/// @param s The text.
/// @return The text without them.
[[nodiscard]] constexpr std::string_view rtrimNewlines(std::string_view s) noexcept
{
    while (!s.empty() && s.back() == '\n')
        s.remove_suffix(1);
    return s;
}

/// Escapes newlines and other control characters for display.
/// @param s The text.
/// @return The escaped text.
[[nodiscard]] std::string escapeForDisplay(std::string_view s);

/// Rewrites standalone `_` tokens in an expect-expr expression to reference
/// an internal binding name. In Endo, `_` is the wildcard pattern (and in
/// expression position a partial-application placeholder), so it cannot be
/// used as a real variable. To let users keep writing `_` in expect-expr,
/// we textually replace each standalone `_` (not embedded in a longer
/// identifier, not inside a string literal) with the internal name before
/// compiling. Escapes inside string literals (`\"`, `\\`) are respected.
/// @param expr The expression.
/// @param replacement The internal name.
/// @return The expression with that name.
[[nodiscard]] std::string rewriteUnderscoreTokens(std::string_view expr, std::string_view replacement);

/// Compares what a test printed with its `# expect:` lines, apart from newlines at the end.
/// @param testFile The test.
/// @param output What it printed.
/// @return How they differ; nothing if they do not, or if the test has no such line.
[[nodiscard]] std::optional<std::string> outputMismatch(TestFile const& testFile, std::string_view output);

} // namespace endo::test
