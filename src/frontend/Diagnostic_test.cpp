// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstddef>
#include <cstdint>
#include <ranges>
#include <string>
#include <string_view>

#include <frontend/Diagnostic.hpp>

using endo::frontend::Diagnostic;
using endo::frontend::Diagnostics;
using endo::frontend::formatDiagnostic;
using endo::frontend::printable;
using endo::frontend::Severity;
using endo::frontend::SourceRange;
using endo::frontend::Tabs;

namespace
{

/// A range within one line.
[[nodiscard]] SourceRange onLine(uint32_t line, uint32_t column, uint32_t endColumn)
{
    return { .line = line, .column = column, .endLine = line, .endColumn = endColumn };
}

/// An error without a hint in the file "t.endo".
[[nodiscard]] Diagnostic errorAt(SourceRange range)
{
    return { .severity = Severity::Error, .message = "m", .file = "t.endo", .range = range, .hint = {} };
}

/// The source line and the caret line of an error at a range, as formatDiagnostic writes them.
[[nodiscard]] std::string excerpt(std::string_view source, SourceRange range)
{
    auto const text = formatDiagnostic(errorAt(range), source);
    return text.substr(text.find("  | "));
}

} // namespace

TEST_CASE("formatDiagnostic writes message, place, source line, caret and fix", "[frontend][diagnostics]")
{
    auto diagnostics = Diagnostics { "t.endo" };
    diagnostics.error(onLine(1, 9, 10), "unknown name 'y'", "define y");

    CHECK(formatDiagnostic(diagnostics.all().front(), "let x = y")
          == "error: unknown name 'y'\n"
             "  --> t.endo:1:9\n"
             "  | let x = y\n"
             "            ^\n"
             "  fix: define y\n");
}

TEST_CASE("formatDiagnostic names warnings and notes and omits an empty fix", "[frontend][diagnostics]")
{
    auto diagnostics = Diagnostics { "a/b.endo" };
    diagnostics.warning(onLine(2, 1, 2), "careful");
    diagnostics.note(onLine(1, 2, 3), "defined here");

    CHECK(formatDiagnostic(diagnostics.all()[0], "ab\ncd\n")
          == "warning: careful\n"
             "  --> a/b.endo:2:1\n"
             "  | cd\n"
             "    ^\n");
    CHECK(formatDiagnostic(diagnostics.all()[1], "ab\ncd\n")
          == "note: defined here\n"
             "  --> a/b.endo:1:2\n"
             "  | ab\n"
             "     ^\n");
}

TEST_CASE("formatDiagnostic shows only the place of a typed line", "[frontend][diagnostics]")
{
    auto diagnostics = Diagnostics { "" };
    diagnostics.error(onLine(1, 1, 2), "m");
    CHECK(formatDiagnostic(diagnostics.all().front(), "x") == "error: m\n  --> 1:1\n  | x\n    ^\n");
}

TEST_CASE("The caret stays under its character", "[frontend][diagnostics]")
{
    // A two byte character is one column.
    CHECK(excerpt("let ü = y", onLine(1, 9, 10)) == "  | let ü = y\n            ^\n");
    // A wide character is one column of the source and two of the terminal.
    CHECK(excerpt("let 好 = y", onLine(1, 9, 10)) == "  | let 好 = y\n             ^\n");
    // A combining mark is a column of the source and none of the terminal.
    CHECK(excerpt("let e\u0301 = y", onLine(1, 10, 11)) == "  | let e\u0301 = y\n            ^\n");
    // A tab is repeated, so that both lines indent alike.
    CHECK(excerpt("\tlet\tx = y", onLine(1, 10, 11)) == "  | \tlet\tx = y\n    \t   \t    ^\n");
}

TEST_CASE("One caret for each column of the range", "[frontend][diagnostics]")
{
    CHECK(excerpt("let abc = 1", onLine(1, 5, 8)) == "  | let abc = 1\n        ^^^\n");
    CHECK(excerpt("a 好好 b", onLine(1, 3, 5)) == "  | a 好好 b\n      ^^^^\n");
    CHECK(excerpt("a\tb", onLine(1, 1, 4)) == "  | a\tb\n    ^\t^\n");
    // A tab that opens the range gets one caret; more would not line up.
    CHECK(excerpt("\tab", onLine(1, 1, 4)) == "  | \tab\n    ^\n");
    // An empty range still shows where it is.
    CHECK(excerpt("abc", onLine(1, 2, 2)) == "  | abc\n     ^\n");
}

TEST_CASE("A range over several lines shows the first one", "[frontend][diagnostics]")
{
    auto const range = SourceRange { .line = 1, .column = 5, .endLine = 2, .endColumn = 3 };
    CHECK(excerpt("foo (a\n b)", range) == "  | foo (a\n        ^^\n");
}

TEST_CASE("Of a very long line, only what is around the place is shown", "[frontend][diagnostics]")
{
    auto const many = [](std::size_t count, std::string_view text = "a") {
        return std::views::repeat(text, count) | std::views::join | std::ranges::to<std::string>();
    };
    CHECK(excerpt(many(200), onLine(1, 1, 2)) == "  | " + many(200) + "\n    ^\n");
    CHECK(excerpt("x" + many(999), onLine(1, 1, 2)) == "  | x" + many(199) + "…\n    ^\n");
    CHECK(excerpt(many(500) + "x" + many(500), onLine(1, 501, 502))
          == "  | …" + many(80) + "x" + many(119) + "…\n    " + many(81, " ") + "^\n");
    CHECK(excerpt(many(500, "ü") + "x" + many(500, "好"), onLine(1, 501, 503))
          == "  | …" + many(80, "ü") + "x" + many(119, "好") + "…\n    " + many(81, " ") + "^^^\n");
    // Behind the end of the line
    CHECK(excerpt(many(500), onLine(1, 501, 502)) == "  | …" + many(200) + "\n    " + many(201, " ") + "^\n");
    // A range that is longer than what is shown
    CHECK(excerpt(many(999), onLine(1, 1, 999)) == "  | " + many(200) + "…\n    " + many(201, "^") + "\n");
}

TEST_CASE("A range outside the source is shown without failing", "[frontend][diagnostics]")
{
    // At the end of a line, as for a token that is missing.
    CHECK(excerpt("ab", onLine(1, 3, 4)) == "  | ab\n      ^\n");
    // Far behind the end of a line.
    CHECK(excerpt("ab", onLine(1, 40, 50)) == "  | ab\n      ^\n");
    // Behind the last line.
    CHECK(excerpt("ab\n", onLine(9, 4, 5)) == "  | \n    ^\n");
    // On an empty line, and in an empty file.
    CHECK(excerpt("a\n\nb", onLine(2, 1, 2)) == "  | \n    ^\n");
    CHECK(excerpt("", onLine(1, 1, 1)) == "  | \n    ^\n");
}

TEST_CASE("formatDiagnostic does not show the carriage return of CRLF", "[frontend][diagnostics]")
{
    CHECK(excerpt("ab\r\ncd\r\n", onLine(1, 2, 9)) == "  | ab\n     ^\n");
    CHECK_THAT(formatDiagnostic(errorAt(onLine(2, 1, 2)), "ab\r\ncd\r\n"),
               !Catch::Matchers::ContainsSubstring("\r"));
}

TEST_CASE("Control characters of the source do not reach the terminal", "[frontend][diagnostics]")
{
    // Each one is a character of its own, so the caret stays under the 'x'.
    CHECK(excerpt("a\rx", onLine(1, 3, 4)) == "  | a\uFFFDx\n      ^\n");
    CHECK(excerpt("a\x1b[2Jx", onLine(1, 6, 7)) == "  | a\uFFFD[2Jx\n         ^\n");
    CHECK(excerpt("a\x7fx", onLine(1, 3, 4)) == "  | a\uFFFDx\n      ^\n");
    CHECK(excerpt("a\u009bx", onLine(1, 3, 4)) == "  | a\uFFFDx\n      ^\n");
    CHECK(excerpt("a\u202Ex", onLine(1, 3, 4)) == "  | a\uFFFDx\n      ^\n");
    CHECK(excerpt(std::string_view { "a\0x", 3 }, onLine(1, 3, 4)) == "  | a\uFFFDx\n      ^\n");
    // A byte that is no UTF-8 counts as one character too.
    CHECK(excerpt("a\x9bx", onLine(1, 3, 4)) == "  | a\uFFFDx\n      ^\n");
    CHECK(excerpt("a\tx", onLine(1, 3, 4)) == "  | a\tx\n     \t^\n");
}

TEST_CASE("Control characters in the texts of a diagnostic do not reach the terminal",
          "[frontend][diagnostics]")
{
    auto const diagnostic = Diagnostic { .severity = Severity::Error,
                                         .message = "bad '\x1b[0m'",
                                         .file = "t\r.endo",
                                         .range = onLine(1, 1, 2),
                                         .hint = "drop '\n'" };
    CHECK(formatDiagnostic(diagnostic, "x")
          == "error: bad '\uFFFD[0m'\n"
             "  --> t\uFFFD.endo:1:1\n"
             "  | x\n"
             "    ^\n"
             "  fix: drop '\uFFFD'\n");
}

TEST_CASE("printable replaces what a terminal would obey", "[frontend][diagnostics]")
{
    CHECK(printable("a\nb") == "a\uFFFDb");
    CHECK(printable("a\x1b[2J") == "a\uFFFD[2J");
    CHECK(printable("a\u0085b") == "a\uFFFDb");
    CHECK(printable("a\u2028b") == "a\uFFFDb");
    CHECK(printable("a\u2029b") == "a\uFFFDb");
    CHECK(printable("a\u202Eb") == "a\uFFFDb");
    CHECK(printable("a\x9b"
                    "b\xc3")
          == "a\uFFFDb\uFFFD");
    CHECK(printable("ordinary text: ä€😀") == "ordinary text: ä€😀");
}

TEST_CASE("printable keeps tabs unless they are to be replaced", "[frontend][diagnostics]")
{
    CHECK(printable("a\tb") == "a\tb");
    CHECK(printable("a\tb", Tabs::Keep) == "a\tb");
    CHECK(printable("a\tb", Tabs::Replace) == "a\uFFFDb");
}

TEST_CASE("A line separator in the source line is one column", "[frontend][diagnostics]")
{
    CHECK(excerpt("a\u2028x", onLine(1, 3, 4)) == "  | a\uFFFDx\n      ^\n");
}

TEST_CASE("A tab is replaced in the name of the file only", "[frontend][diagnostics]")
{
    auto const diagnostic = Diagnostic { .severity = Severity::Error,
                                         .message = "a\tb",
                                         .file = "t\t.endo",
                                         .range = onLine(1, 1, 2),
                                         .hint = "c\td" };
    CHECK(formatDiagnostic(diagnostic, "x\ty")
          == "error: a\tb\n"
             "  --> t\uFFFD.endo:1:1\n"
             "  | x\ty\n"
             "    ^\n"
             "  fix: c\td\n");
}

TEST_CASE("A diagnostic without a place shows neither position nor source", "[frontend][diagnostics]")
{
    CHECK(formatDiagnostic(errorAt({}), "let x = 1") == "error: m\n  --> t.endo\n");

    auto diagnostic = errorAt({});
    diagnostic.hint = "h";
    CHECK(formatDiagnostic(diagnostic, "let x = 1") == "error: m\n  --> t.endo\n  fix: h\n");
}

TEST_CASE("A byte order mark is not a column", "[frontend][diagnostics]")
{
    CHECK(excerpt("\uFEFFab", onLine(1, 2, 3)) == "  | ab\n     ^\n");
}

TEST_CASE("Diagnostics keeps the order and knows whether there is an error", "[frontend][diagnostics]")
{
    auto diagnostics = Diagnostics { "t.endo" };
    CHECK(diagnostics.all().empty());
    CHECK_FALSE(diagnostics.hasErrors());

    diagnostics.warning(onLine(3, 1, 2), "first", "a hint");
    diagnostics.note(onLine(1, 1, 2), "second");
    CHECK_FALSE(diagnostics.hasErrors());

    diagnostics.error(onLine(2, 1, 2), "third");
    CHECK(diagnostics.hasErrors());

    REQUIRE(diagnostics.all().size() == 3);
    auto const& first = diagnostics.all()[0];
    CHECK(first.severity == Severity::Warning);
    CHECK(first.message == "first");
    CHECK(first.file == "t.endo");
    CHECK(first.range == onLine(3, 1, 2));
    CHECK(first.hint == "a hint");
    CHECK(diagnostics.all()[1].severity == Severity::Note);
    CHECK(diagnostics.all()[1].hint.empty());
    CHECK(diagnostics.all()[2].severity == Severity::Error);
}
