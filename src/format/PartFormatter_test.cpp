// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <format/PartFormatter.hpp>
#include <frontend/Fixes.hpp>
#include <frontend/syntax/Parser.hpp>

using namespace endo::format;
using namespace endo::frontend;

namespace
{

/// @return The text after a change; `same` if there is none.
[[nodiscard]] std::string changed(SourceLines const& lines, std::optional<TextEdit> const& edit)
{
    if (!edit)
        return "same";
    auto diagnostic = Diagnostic {};
    diagnostic.fix = { *edit };
    return applyFixes(lines.source(), std::span { &diagnostic, 1 });
}

[[nodiscard]] std::string formattedPart(std::string source, LineSpan span)
{
    auto const lines = SourceLines { std::move(source) };
    auto const result = formatPart(lines, "t.endo", span);
    return result ? changed(lines, *result) : "mistake";
}

/// Reads a text with a `^` at the cursor.
[[nodiscard]] std::pair<SourceLines, SourcePosition> marked(std::string_view text)
{
    auto const at = text.find('^');
    auto lines = SourceLines { std::string { text.substr(0, at) }.append(text.substr(at + 1)) };
    auto const position = lines.positionAt(at);
    return { std::move(lines), position };
}

[[nodiscard]] std::string withNewLine(std::string_view text)
{
    auto const [lines, position] = marked(text);
    auto diagnostics = Diagnostics { "t.endo" };
    return changed(lines,
                   indentNewLine(lines, syntax::parse(lines.source(), "t.endo", diagnostics), position));
}

[[nodiscard]] std::string withArm(std::string_view text)
{
    auto const [lines, position] = marked(text);
    return changed(lines, alignArm(lines, position));
}

} // namespace

TEST_CASE("Part: only the statements in the lines", "[format][part]")
{
    constexpr auto Source = std::string_view { "let a  = 1\n\n# b\nlet b  = 2\nlet c =\n  3\nlet d  = 4\n" };
    CHECK(formattedPart(std::string { Source }, { .first = 4, .last = 4 })
          == "let a  = 1\n\n# b\nlet b = 2\nlet c =\n  3\nlet d  = 4\n");
    CHECK(formattedPart(std::string { Source }, { .first = 2, .last = 3 }) == "same");
    CHECK(formattedPart("let a = 1\nlet b  = 2\n", { .first = 1, .last = 1 }) == "same");
    CHECK(formattedPart("let a = 1\nlet =\n", { .first = 1, .last = 1 }) == "mistake");
}

TEST_CASE("Part: a line in a statement stands for all of it", "[format][part]")
{
    CHECK(formattedPart("let f x =\n  let y  = x\n  y\nlet d  = 4\n", { .first = 2, .last = 2 })
          == "let f x =\n    let y = x\n    y\nlet d  = 4\n");
}

TEST_CASE("Typing: a new line", "[format][typing]")
{
    CHECK(withNewLine("let f x =\n^") == "let f x =\n    ");
    CHECK(withNewLine("let f x = # why\n^") == "let f x = # why\n    ");
    CHECK(withNewLine("    if a then\n    ^") == "    if a then\n        ");
    CHECK(withNewLine("    f x\n^") == "    f x\n    ");
    CHECK(withNewLine("let f x =\n    ^") == "same");
    CHECK(withNewLine("let a = 1\n^") == "same");
    CHECK(withNewLine("let b = a ==\n^") == "same");
    CHECK(withNewLine("\n^") == "same");
    CHECK(withNewLine("    (* a =\n^ *)") == "same");
    CHECK(withNewLine("# a =\n^") == "same");
}

TEST_CASE("Typing: an arm", "[format][typing]")
{
    CHECK(withArm("    match x with\n        |^") == "    match x with\n    |");
    CHECK(withArm("    match x with\n    | 1 ->\n        2\n        |^")
          == "    match x with\n    | 1 ->\n        2\n    |");
    CHECK(withArm("match x with\n|^") == "same");
    CHECK(withArm("let a = b\n    |^") == "same");
    CHECK(withArm("match x with\n| 1 |^") == "same");
}
