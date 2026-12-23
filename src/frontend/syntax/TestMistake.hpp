// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <format>
#include <string>
#include <string_view>

#include <frontend/syntax/TestHint.hpp>
#include <frontend/syntax/TestParser.hpp>

namespace endo::frontend::syntax::testing
{

/// A source with one mistake.
struct Mistake
{
    std::string_view source;
    uint32_t line;            ///< Where the error is.
    uint32_t column;          ///< Where the error is.
    std::string_view message; ///< The message, or a part of it.
    std::string_view hint;    ///< A part of the hint; empty if it does not matter.
};

/// @return What is reported for a source, if it is not one error at the right place with the right text;
///         otherwise what is wrong with the code in its hint, or nothing.
[[nodiscard]] inline std::string differenceFrom(Mistake const& mistake)
{
    auto const result = parsed(mistake.source);
    auto const isRight = [&](Diagnostic const& error) {
        return error.message.contains(mistake.message) && error.hint.contains(mistake.hint)
               && error.range.line == mistake.line && error.range.column == mistake.column;
    };
    if (result.diagnostics.size() == 1 && isRight(result.diagnostics.front()))
        return brokenHints(result);
    return std::format("{} errors:\n{}", result.diagnostics.size(), shown(result, mistake.source));
}

} // namespace endo::frontend::syntax::testing
