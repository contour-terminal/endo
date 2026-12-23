// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstdint>
#include <string>
#include <string_view>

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

/// Checks that there is one error, and what it says.
inline void checkMistake(Mistake const& mistake)
{
    auto const result = parsed(mistake.source);
    CAPTURE(mistake.source, shown(result, mistake.source));
    // A REQUIRE that fails throws, and AddressSanitizer then stops the whole program with a false alarm.
    CHECK(result.diagnostics.size() == 1);
    if (result.diagnostics.size() != 1)
        return;
    auto const& error = result.diagnostics.front();
    CHECK_THAT(error.message, Catch::Matchers::ContainsSubstring(std::string { mistake.message }));
    CHECK(error.range.line == mistake.line);
    CHECK(error.range.column == mistake.column);
    CHECK_THAT(error.hint, Catch::Matchers::ContainsSubstring(std::string { mistake.hint }));
}

} // namespace endo::frontend::syntax::testing
