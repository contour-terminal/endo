// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Fixes.hpp>

using namespace endo::frontend;

namespace
{

/// @return A diagnostic with a fix.
[[nodiscard]] Diagnostic withFix(std::vector<TextEdit> fix)
{
    return { .severity = Severity::Error,
             .message = "wrong",
             .file = "t.endo",
             .range = {},
             .hint = {},
             .fix = std::move(fix) };
}

/// @return A change in line 1.
[[nodiscard]] TextEdit change(uint32_t from, uint32_t to, std::string text)
{
    return { .range = { .line = 1, .column = from, .endLine = 1, .endColumn = to }, .text = std::move(text) };
}

} // namespace

TEST_CASE("Fixes change a text at their places", "[frontend][fixes]")
{
    auto const fixed = [](std::string_view source, std::vector<Diagnostic> const& diagnostics) {
        return applyFixes(source, diagnostics);
    };
    CHECK(fixed("abc\n", {}) == "abc\n");
    CHECK(fixed("abc\n", { withFix({}) }) == "abc\n");
    CHECK(fixed("abc", { withFix({ change(4, 4, "!") }) }) == "abc!");
    CHECK(fixed("abc", { withFix({ change(3, 4, "C") }), withFix({ change(1, 2, "A") }) }) == "AbC");
    // What touches does not overlap.
    CHECK(fixed("abc", { withFix({ change(1, 2, ""), change(2, 2, "x"), change(2, 3, "") }) }) == "xc");
    // Of two that overlap, the first one counts, as a whole.
    CHECK(fixed("abc", { withFix({ change(1, 3, "X") }), withFix({ change(2, 3, "Y"), change(4, 4, "!") }) })
          == "Xc");
    CHECK(fixed("abc", { withFix({ change(2, 2, "1") }), withFix({ change(2, 2, "2") }) }) == "a1bc");
    // The same change twice is no conflict.
    CHECK(fixed("abc", { withFix({ change(2, 2, "1") }), withFix({ change(2, 2, "1"), change(4, 4, "!") }) })
          == "a1bc!");
}

TEST_CASE("Fixes keep what belongs to the whole text", "[frontend][fixes]")
{
    auto const line = std::vector { withFix({ change(1, 1, "uses net\n\n") }) };
    CHECK(applyFixes("f ()\r\ng ()\r\n", line) == "uses net\r\n\r\nf ()\r\ng ()\r\n");
    CHECK(applyFixes("\uFEFFf ()", line) == "\uFEFFuses net\n\nf ()");
    // Columns count characters.
    CHECK(applyFixes("äöü", std::vector { withFix({ change(3, 4, "u") }) }) == "äöu");
}

TEST_CASE("Fixes know where the rest of the text went", "[frontend][fixes]")
{
    auto const corrected =
        correctText("abcdef", std::vector { withFix({ change(1, 1, "__"), change(3, 5, "X") }) });
    CHECK(corrected.text == "__abXef");
    auto const moved = [&](std::size_t offset) {
        return movedOffset(corrected.parts, offset);
    };
    CHECK(moved(0) == 2);
    CHECK(moved(1) == 3);
    // What is replaced is where the new part starts.
    CHECK(moved(2) == 4);
    CHECK(moved(3) == 4);
    CHECK(moved(4) == 5);
    CHECK(moved(6) == 7);
    CHECK(movedOffset({}, 3) == 3);
}
