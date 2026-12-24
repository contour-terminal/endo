// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <typedtree/TestText.hpp>
#include <typedtree/TestTree.hpp>
#include <typedtree/Text.hpp>
#include <typedtree/TextForms.hpp>

using namespace endo::typedtree;
using namespace endo::typedtree::test;

namespace
{

/// A text and the only error it gives.
struct BrokenText
{
    std::string rule; ///< What is wrong; shown if the test fails.
    std::string text;
    std::string message;
    uint32_t line {};
    uint32_t column {};
};

void checkBroken(std::vector<BrokenText> const& cases)
{
    for (auto const& tested: cases)
    {
        INFO(tested.rule);
        INFO(tested.text.substr(0, 1'000));
        auto const errors = errorsOf(tested.text);
        REQUIRE(errors.size() == 1);
        CHECK(errors.front().message == tested.message);
        CHECK(errors.front().line == tested.line);
        CHECK(errors.front().column == tested.column);
    }
}

/// @return Where each token of a text starts. Written without the tokenizer, which is under test.
std::vector<std::size_t> tokenStarts(std::string_view text)
{
    auto starts = std::vector<std::size_t> {};
    auto isInString = false;
    auto isInWord = false;
    auto isEscaped = false;
    for (auto const index: std::views::iota(std::size_t { 0 }, text.size()))
    {
        auto const c = text[index];
        if (isInString)
        {
            isInString = c != '"' || isEscaped;
            isEscaped = c == '\\' && !isEscaped;
            continue;
        }
        auto const isWordPart = !std::string_view { " \n()\"" }.contains(c);
        if (c != ' ' && c != '\n' && !(isWordPart && isInWord))
            starts.push_back(index);
        isInWord = isWordPart;
        isInString = c == '"';
    }
    return starts;
}

} // namespace

// {{{ the whole text

TEST_CASE("TextErrors.around_the_tree")
{
    checkBroken({
        {
            .rule = "empty",
            .text = "",
            .message = "expected '(tree', found the end of the text",
            .line = 1,
            .column = 1,
        },
        {
            .rule = "only space",
            .text = " \n  ",
            .message = "expected '(tree', found the end of the text",
            .line = 2,
            .column = 3,
        },
        {
            .rule = "only a comment",
            .text = "; nothing",
            .message = "expected '(tree', found the end of the text",
            .line = 1,
            .column = 1,
        },
        {
            .rule = "only a comment and a line break",
            .text = "; nothing\n",
            .message = "expected '(tree', found the end of the text",
            .line = 2,
            .column = 1,
        },
        {
            .rule = "a byte order mark",
            .text = "\xEF\xBB\xBF" + readGolden("inc"),
            .message = "the text starts with a byte order mark",
            .line = 1,
            .column = 1,
        },
        {
            .rule = "no tree",
            .text = "tree",
            .message = "expected '(tree', found 'tree'",
            .line = 1,
            .column = 1,
        },
        {
            .rule = "another word",
            .text = "(three",
            .message = "expected 'tree', found 'three'",
            .line = 1,
            .column = 2,
        },
        {
            .rule = "another version",
            .text = "(tree 5 …",
            .message = "unsupported version 5",
            .line = 1,
            .column = 7,
        },
        {
            .rule = "a script with the version of sessions",
            .text = "(tree 4 \"a\" script",
            .message = "a script has version 3",
            .line = 1,
            .column = 13,
        },
        {
            .rule = "a session with the version of scripts",
            .text = "(tree 3 \"a\" session",
            .message = "a session has version 4",
            .line = 1,
            .column = 13,
        },
        {
            .rule = "a session without a name",
            .text = "(tree 4 \"a\" session (types)",
            .message = "expected a string, found '('",
            .line = 1,
            .column = 21,
        },
        {
            .rule = "a session with the name of a module",
            .text = R"((tree 4 "" session "Geometry")",
            .message = "the name of a session has to start with 'session:'",
            .line = 1,
            .column = 20,
        },
        {
            .rule = "the version before",
            .text = "(tree 2 \"a\" script (types) (uses) (main (notChecked) (cleanup)))",
            .message = "unsupported version 2",
            .line = 1,
            .column = 7,
        },
        {
            .rule = "no version",
            .text = "(tree \"a\"",
            .message = "expected the version, found a string",
            .line = 1,
            .column = 7,
        },
        {
            .rule = "no file name",
            .text = "(tree 3 script",
            .message = "expected a string, found 'script'",
            .line = 1,
            .column = 9,
        },
        {
            .rule = "another kind of file",
            .text = "(tree 3 \"a\" library",
            .message = "expected one of script, module, session, found 'library'",
            .line = 1,
            .column = 13,
        },
        {
            .rule = "something behind the tree",
            .text = readGolden("inc") + "(tree 3",
            .message = "expected the end of the text, found '('",
            .line = 18,
            .column = 1,
        },
        {
            .rule = "one parenthesis too many",
            .text = readGolden("inc") + ")",
            .message = "expected the end of the text, found ')'",
            .line = 18,
            .column = 1,
        },
        {
            .rule = "100,000 parentheses",
            .text = std::string(100'000, '('),
            .message = "nested too deeply",
            .line = 1,
            .column = 1'001,
        },
    });
}

TEST_CASE("TextErrors.sections")
{
    auto const around = TextAround {};
    auto const value = std::string { R"((value 0 "v" (type 0) (generics)))" };
    auto const opaque = std::string { R"((opaque "" "T" 0))" };
    checkBroken({
        {
            .rule = "no types",
            .text = "(tree 3 \"t\" script\n(uses))",
            .message = "expected 'types', found 'uses'",
            .line = 2,
            .column = 2,
        },
        {
            .rule = "no uses",
            .text = "(tree 3 \"t\" script (types)\n(main (notChecked) (cleanup)))",
            .message = "expected 'uses', found 'main'",
            .line = 2,
            .column = 2,
        },
        {
            .rule = "no main",
            .text = "(tree 3 \"t\" script (types) (uses)\n)",
            .message = "expected '(', found ')'",
            .line = 2,
            .column = 1,
        },
        {
            .rule = "a type declaration behind a value",
            .text = around.declarations(value + " " + opaque),
            .message = "'opaque' cannot stand after 'value'",
            .line = 2,
            .column = 36,
        },
        {
            .rule = "uses again",
            .text = around.declarations(opaque + " (uses)"),
            .message = "'uses' cannot stand after 'opaque'",
            .line = 2,
            .column = 20,
        },
        {
            .rule = "types again",
            .text = around.declarations("(types)"),
            .message = "'types' cannot stand after 'uses'",
            .line = 2,
            .column = 2,
        },
        {
            .rule = "uses twice",
            .text = around.declarations("(uses)"),
            .message = "'uses' stands twice",
            .line = 2,
            .column = 2,
        },
        {
            .rule = "something behind main",
            .text = around.declarations("(main (notChecked) (cleanup)) " + value),
            .message = "expected ')', found '('",
            .line = 2,
            .column = 31,
        },
        {
            .rule = "an unknown declaration",
            .text = around.declarations("(class \"T\")"),
            .message = "expected a declaration, found 'class'",
            .line = 2,
            .column = 2,
        },
        {
            .rule = "a module behind a type",
            .text = around.onlyUses(R"((opaque "m" "T" 0) (module "m"))"),
            .message = "'module' cannot stand after 'opaque'",
            .line = 2,
            .column = 21,
        },
        {
            .rule = "a type behind a built-in",
            .text = around.onlyUses(R"((builtin "b" (type 0) (arity 0) (generics)) (opaque "m" "T" 0))"),
            .message = "'opaque' cannot stand after 'builtin'",
            .line = 2,
            .column = 46,
        },
        {
            .rule = "a built-in behind an import",
            .text = around.onlyUses(R"((import "m" "b" (type 0) (arity 0) (generics)) (builtin "b"))"),
            .message = "'builtin' cannot stand after 'import'",
            .line = 2,
            .column = 49,
        },
        {
            .rule = "a function in uses",
            .text = around.onlyUses("(function 0)"),
            .message = "expected a declaration, found 'function'",
            .line = 2,
            .column = 2,
        },
    });
}

// }}}
// {{{ tokens

TEST_CASE("TextErrors.tokens")
{
    auto const around = TextAround {};
    auto const stringWith = [&](std::string const& content) {
        return around.body("(string \"" + content + "\" 3 @1:1-1:2)");
    };
    checkBroken({
        {
            .rule = "an unterminated string",
            .text = around.body("(string \"abc"),
            .message = "unterminated string",
            .line = 2,
            .column = 9,
        },
        {
            .rule = "a carriage return ends the line too",
            .text = "(tree 3 \"abc\r\n",
            .message = "unterminated string",
            .line = 1,
            .column = 9,
        },
        {
            .rule = "a string at the end of the text",
            .text = "(tree 3 \"abc",
            .message = "unterminated string",
            .line = 1,
            .column = 9,
        },
        {
            .rule = "a backslash at the end of the text",
            .text = "(tree 3 \"abc\\",
            .message = "unknown escape in a string",
            .line = 1,
            .column = 13,
        },
        {
            .rule = "invalid UTF-8 in a comment",
            .text = "; \xC3\xBC \xFF\n(tree",
            .message = "invalid UTF-8",
            .line = 1,
            .column = 5,
        },
        {
            .rule = "a character cut off at the end of a comment",
            .text = "(tree ;\xC3\n1",
            .message = "invalid UTF-8",
            .line = 1,
            .column = 8,
        },
        {
            .rule = "an unknown escape",
            .text = stringWith("ü\\x"),
            .message = "unknown escape in a string",
            .line = 2,
            .column = 11,
        },
        {
            .rule = "no braces",
            .text = stringWith("\\u41"),
            .message = "\\u must be followed by one to six hexadecimal digits in braces",
            .line = 2,
            .column = 10,
        },
        {
            .rule = "no digits",
            .text = stringWith("\\u{}"),
            .message = "\\u must be followed by one to six hexadecimal digits in braces",
            .line = 2,
            .column = 10,
        },
        {
            .rule = "too many digits",
            .text = stringWith("\\u{0000041}"),
            .message = "\\u must be followed by one to six hexadecimal digits in braces",
            .line = 2,
            .column = 10,
        },
        {
            .rule = "no hexadecimal digits",
            .text = stringWith("\\u{4g}"),
            .message = "\\u must be followed by one to six hexadecimal digits in braces",
            .line = 2,
            .column = 10,
        },
        {
            .rule = "a sign",
            .text = stringWith("\\u{-4}"),
            .message = "\\u must be followed by one to six hexadecimal digits in braces",
            .line = 2,
            .column = 10,
        },
        {
            .rule = "a brace that does not close",
            .text = "(tree 3 \"\\u{41",
            .message = "\\u must be followed by one to six hexadecimal digits in braces",
            .line = 1,
            .column = 10,
        },
        {
            .rule = "too large",
            .text = stringWith("\\u{110000}"),
            .message = "\\u{110000} is not a Unicode character",
            .line = 2,
            .column = 10,
        },
        {
            .rule = "a surrogate",
            .text = stringWith("\\u{d800}"),
            .message = "\\u{d800} is not a Unicode character",
            .line = 2,
            .column = 10,
        },
        {
            .rule = "a control character",
            .text = stringWith("a\tb"),
            .message = "a control character must be written as \\u{9}",
            .line = 2,
            .column = 11,
        },
        {
            .rule = "a control character of two bytes",
            .text = stringWith("\u0085"),
            .message = "a control character must be written as \\u{85}",
            .line = 2,
            .column = 10,
        },
        {
            .rule = "invalid UTF-8 in a string",
            .text = stringWith("ü\xFF"),
            .message = "invalid UTF-8",
            .line = 2,
            .column = 11,
        },
        {
            .rule = "invalid UTF-8 elsewhere",
            .text = around.body("(\xFF"),
            .message = "invalid UTF-8",
            .line = 2,
            .column = 2,
        },
        {
            .rule = "a tab",
            .text = around.body("(unit\t"),
            .message = "unexpected character U+0009",
            .line = 2,
            .column = 6,
        },
        {
            .rule = "a carriage return between tokens",
            .text = around.body("(unit \r2"),
            .message = "unexpected character U+000D",
            .line = 2,
            .column = 7,
        },
        {
            .rule = "an escape counts with all its characters",
            .text = stringWith(R"(\u{41}\n\x)"),
            .message = "unknown escape in a string",
            .line = 2,
            .column = 18,
        },
        {
            .rule = "a carriage return alone",
            .text = around.body("(unit\r2"),
            .message = "unexpected character U+000D",
            .line = 2,
            .column = 6,
        },
        {
            .rule = "a character that no word has",
            .text = around.body("(unité"),
            .message = "unexpected character U+00E9",
            .line = 2,
            .column = 6,
        },
        {
            .rule = "a string right behind a word",
            .text = around.body("(string\"a\""),
            .message = "expected a space between two tokens",
            .line = 2,
            .column = 8,
        },
        {
            .rule = "a word right behind a string",
            .text = around.body("(let 1 \"a\"mutable"),
            .message = "expected a space between two tokens",
            .line = 2,
            .column = 11,
        },
    });
}

TEST_CASE("TextErrors.numbers")
{
    auto const around = TextAround {};
    auto const unitAt = [&](std::string const& range) {
        return around.body("(unit 2 " + range + ")");
    };
    auto const badRange = [&](std::string const& range) {
        return BrokenText {
            .rule = "the range " + range,
            .text = unitAt(range),
            .message = "unit: expected a range such as @1:1-1:5, found '" + range + "'",
            .line = 2,
            .column = 9,
        };
    };
    auto const badNumber = [&](std::string const& number, std::string const& message) {
        return BrokenText {
            .rule = "the number " + number,
            .text = around.body("(unit " + number + " @1:1-1:2)"),
            .message = "unit: " + message,
            .line = 2,
            .column = 7,
        };
    };
    checkBroken({
        badRange("@"),
        badRange("@1:1"),
        badRange("@1:1-1"),
        badRange("@1:1-1:"),
        badRange("@1:1-1:2:3"),
        badRange("@1:1:1:2"),
        badRange("@-1:1-1:2"),
        badRange("@1:1-1:2x"),
        badRange("@1.1-1.2"),
        badRange("1:1-1:2"),
        {
            .rule = "a range that does not fit",
            .text = unitAt("@1:1-1:4294967296"),
            .message = "unit: '@1:1-1:4294967296' is out of range",
            .line = 2,
            .column = 9,
        },
        {
            .rule = "a line below 1",
            .text = unitAt("@0:1-1:2"),
            .message = "unit has an invalid range",
            .line = 2,
            .column = 1,
        },
        badNumber("4294967296", "'4294967296' is out of range"),
        badNumber("99999999999999999999999999999999999999999999",
                  "'9999999999999999999999999999999999999999...' is out of range"),
        badNumber("4294967295", "unknown type 4294967295"),
        badNumber("-1", "expected a type, found '-1'"),
        badNumber("02", "expected a type, found '02'"),
        badNumber("2x", "expected a type, found '2x'"),
        badNumber("2.0", "expected a type, found '2.0'"),
        badNumber("two", "expected a type, found 'two'"),
    });
}

TEST_CASE("TextErrors.literals")
{
    auto const around = TextAround {};
    checkBroken({
        {
            .rule = "an integer with a leading zero",
            .text = around.body("(int 007 0 @1:1-1:2)"),
            .message = "'007' is not a written integer",
            .line = 2,
            .column = 1,
        },
        {
            .rule = "an integer with letters",
            .text = around.body("(int 1x 0 @1:1-1:2)"),
            .message = "'1x' is not a written integer",
            .line = 2,
            .column = 1,
        },
        {
            .rule = "a float as an integer",
            .text = around.body("(int 1.0 0 @1:1-1:2)"),
            .message = "int: expected an integer, found '1.0'",
            .line = 2,
            .column = 6,
        },
        {
            .rule = "an integer as a float",
            .text = around.statement("(float 1 4 @1:1-1:2)", "4"),
            .message = "float: expected a float, found '1'",
            .line = 2,
            .column = 8,
        },
        {
            .rule = "a word as a float",
            .text = around.statement("(float infinity 4 @1:1-1:2)", "4"),
            .message = "float: expected a float, found 'infinity'",
            .line = 2,
            .column = 8,
        },
        {
            .rule = "a malformed float",
            .text = around.statement("(float 1.0.0 4 @1:1-1:2)", "4"),
            .message = "float: expected a float, found '1.0.0'",
            .line = 2,
            .column = 8,
        },
        {
            .rule = "a float that does not fit",
            .text = around.statement("(float 1e309 4 @1:1-1:2)", "4"),
            .message = "float: '1e309' is out of range",
            .line = 2,
            .column = 8,
        },
        {
            .rule = "a float that does not fit an f32",
            .text = around.statement("(float 1e39 5 @1:1-1:2)", "5"),
            .message = "float: '1e39' is out of range",
            .line = 2,
            .column = 8,
        },
        {
            .rule = "a float of another type",
            .text = around.body("(float 1.0 0 @1:1-1:2)"),
            .message = "float has type i64, expected f32 or f64",
            .line = 2,
            .column = 1,
        },
    });
}

// }}}
// {{{ every kind of expression and pattern

namespace
{

/// A part of a form.
struct Part
{
    std::string valid;    ///< Something that can stand there.
    std::string expected; ///< How a message calls what must stand there.
};

/// The parts of one kind of expression or pattern.
struct KindParts
{
    std::vector<Part> payload; ///< The parts between the name and the type.
    std::vector<Part> clauses; ///< The clauses, each with a wrong item and the expectation it breaks.
};

using NamedParts = std::vector<std::pair<std::string_view, KindParts>>;

Part local()
{
    return { .valid = "0", .expected = "the number of a local" };
}

Part name()
{
    return { .valid = "\"a\"", .expected = "a string" };
}

Part names()
{
    return { .valid = "(\"a\")", .expected = "'('" };
}

Part target()
{
    return { .valid = "(topLevel 0)", .expected = "'('" };
}

/// The clause with something in it that must not stand there.
Part clauseOf(std::string const& clause, std::string const& expected)
{
    return { .valid = "(" + clause + " @1:1-1:1)", .expected = expected };
}

/// What stands in each kind that has parts of its own. The kinds without are found through the tables.
NamedParts const& exprParts()
{
    static auto const typeArgs = clauseOf("typeArgs", "a type");
    static auto const captures = clauseOf("captures", "the number of a local");
    static auto const parts = NamedParts {
        { "int", { .payload = { { .valid = "1", .expected = "an integer" } }, .clauses = {} } },
        { "float", { .payload = { { .valid = "1.0", .expected = "a float" } }, .clauses = {} } },
        { "string", { .payload = { name() }, .clauses = {} } },
        { "bool", { .payload = { { .valid = "true", .expected = "'true' or 'false'" } }, .clauses = {} } },
        { "local", { .payload = { local() }, .clauses = {} } },
        { "topLevel",
          { .payload = { { .valid = "0", .expected = "the number of a binding" } },
            .clauses = { typeArgs }, }, },
        { "import", { .payload = { name(), name() }, .clauses = { typeArgs } } },
        { "builtin", { .payload = { name() }, .clauses = { typeArgs } } },
        { "callDirect", { .payload = { target() }, .clauses = { typeArgs } } },
        { "partial", { .payload = { target() }, .clauses = { typeArgs } } },
        { "lambda",
          { .payload = {},
            .clauses = { clauseOf("params", "'('"),
                         captures,
                         clauseOf(
                             "notChecked",
                             "one of requires, ensures, where, decreases, invariant, assert, assume"), }, }, },
        { "arith",
          { .payload = { { .valid = "add", .expected = "one of add, sub, mul, div, mod, pow" } },
            .clauses = {}, }, },
        { "compare",
          { .payload = { { .valid = "eq", .expected = "one of eq, ne, lt, le, gt, ge" } }, .clauses = {} }, },
        { "block", { .payload = {}, .clauses = { clauseOf("cleanup", "'('") } } },
        { "let", { .payload = { local(), name() }, .clauses = {} } },
        { "initTopLevel",
          { .payload = { { .valid = "0", .expected = "the number of a binding" } }, .clauses = {} }, },
        { "assign", { .payload = { { .valid = "(local 0)", .expected = "'('" } }, .clauses = {} } },
        { "forList", { .payload = { local(), name() }, .clauses = {} } },
        { "forRange", { .payload = { local(), name() }, .clauses = {} } },
        { "forSeq", { .payload = { local(), name() }, .clauses = {} } },
        { "record", { .payload = { names() }, .clauses = {} } },
        { "updateRecord", { .payload = { names() }, .clauses = {} } },
        { "case", { .payload = { name() }, .clauses = {} } },
        { "field", { .payload = { name() }, .clauses = {} } },
        { "lazy", { .payload = {}, .clauses = { captures } } },
        { "seq", { .payload = {}, .clauses = { captures } } },
        { "tryWith",
          { .payload = { { .valid = "0", .expected = "the number of a tryWith" } },
            .clauses = { clauseOf("catches", "a type") }, }, },
        { "command",
          { .payload = { { .valid = "print", .expected = "one of print, capture" } }, .clauses = {} }, },
        { "exitWith",
          { .payload = { { .valid = "function", .expected = "'(try' or 'function'" } }, .clauses = {} }, },
    };
    return parts;
}

NamedParts const& patternParts()
{
    static auto const parts = NamedParts {
        { "bind", { .payload = { local(), name() }, .clauses = {} } },
        { "literal", { .payload = { { .valid = "1", .expected = "a literal" } }, .clauses = {} } },
        { "record", { .payload = { names() }, .clauses = {} } },
        { "case", { .payload = { name() }, .clauses = {} } },
        { "as", { .payload = { local(), name() }, .clauses = {} } },
    };
    return parts;
}

/// Puts an expression or pattern into a tree, at the start of line 2.
using Surround = std::string (*)(std::string const&);

/// Checks one kind with each of its parts missing, doubled and of a wrong type.
void checkParts(std::string const& kind, KindParts const& parts, Surround surround)
{
    // Starts a form and gives the column behind it.
    struct Start
    {
        std::string text;

        void add(std::string const& part) { text += " " + part; }

        [[nodiscard]] uint32_t nextColumn() const { return static_cast<uint32_t>(text.size()) + 2; }
    };

    constexpr auto Range = std::string_view { "@1:1-1:2" };
    auto const broken = [&](std::string const& rule,
                            Start const& start,
                            std::string const& rest,
                            std::string const& expected,
                            std::string const& found) {
        checkBroken({
            {
                .rule = std::format("{}: {}", kind, rule),
                .text = surround(start.text + " " + rest),
                .message = std::format("{}: expected {}, found {}", kind, expected, found),
                .line = 2,
                .column = start.nextColumn(),
            },
        });
    };

    auto start = Start { "(" + kind };
    for (auto const& [valid, expected]: parts.payload)
    {
        // A range can stand in no payload.
        broken("a payload of the wrong type", start, "@9:9-9:9 0", expected, "'@9:9-9:9'");
        broken("the end instead of a payload", start, ")", expected, "')'");
        start.add(valid);
    }
    broken("too much payload", start, "\"extra\" 0 @1:1-1:2)", "a type", "a string");
    broken("no type", start, std::string { Range }, "a type", "'@1:1-1:2'");
    start.add("0");
    broken("no range", start, ")", "a range such as @1:1-1:5", "')'");
    broken("a second type", start, "0 @1:1-1:2)", "a range such as @1:1-1:5", "'0'");
    start.add(std::string { Range });

    for (auto const& [wrong, expected]: parts.clauses)
    {
        auto const clause = wrong.substr(1, wrong.find(' ') - 1);
        broken("no clause", start, ")", std::format("'({}'", clause), "')'");
        broken("a word instead of a clause", start, "extra)", std::format("'({}'", clause), "'extra'");
        auto inside = Start { start.text + " (" + clause };
        broken("a wrong item in a clause", inside, "@9:9-9:9)", expected, "'@9:9-9:9'");
        if (clause == "catches")
            inside.add("0");
        start = Start { inside.text + ")" };
    }
}

/// @return The parts of a kind; none if the table does not have it.
KindParts partsOf(NamedParts const& all, std::string_view kind)
{
    auto const found = std::ranges::find(all, kind, &NamedParts::value_type::first);
    return found == all.end() ? KindParts {} : found->second;
}

/// Calls a function with the name of each alternative of a variant, and whether it has parts of its own.
template <typename Variant>
void forEachKind(auto const& check)
{
    [&]<std::size_t... Index>(std::index_sequence<Index...> /*indices*/) {
        (check(text::NameOf<std::variant_alternative_t<Index, Variant>>), ...);
    }(std::make_index_sequence<std::variant_size_v<Variant>> {});
}

std::string asBody(std::string const& expression)
{
    return TextAround {}.body(expression);
}

std::string asPattern(std::string const& pattern)
{
    return TextAround {}.body("(match 0 @1:1-1:2 (local 0 0 @1:1-1:2) (arm\n" + pattern);
}

} // namespace

TEST_CASE("TextErrors.parts_of_expressions")
{
    forEachKind<ExprKind>(
        [](std::string_view kind) { checkParts(std::string { kind }, partsOf(exprParts(), kind), asBody); });
}

TEST_CASE("TextErrors.parts_of_patterns")
{
    forEachKind<PatternKind>([](std::string_view kind) {
        checkParts(std::string { kind }, partsOf(patternParts(), kind), [](std::string const& pattern) {
            // The pattern starts line 3; one line break less makes it line 2.
            return replaced(asPattern(pattern), "(notChecked)\n(match", "(notChecked) (match");
        });
    });
}

TEST_CASE("TextErrors.expressions")
{
    auto const around = TextAround {};
    checkBroken({
        {
            .rule = "an unknown node",
            .text = around.body("(frobnicate 0)"),
            .message = "unknown node 'frobnicate'",
            .line = 2,
            .column = 2,
        },
        {
            .rule = "a node without a name",
            .text = around.body("(0 1)"),
            .message = "expected the name of a node, found '0'",
            .line = 2,
            .column = 2,
        },
        {
            .rule = "no expression",
            .text = around.body(""),
            .message = "expected '(', found ')'",
            .line = 3,
            .column = 1,
        },
        {
            .rule = "a word as a child",
            .text = around.body("(negate 0 @1:1-1:2 x"),
            .message = "expected '(', found 'x'",
            .line = 2,
            .column = 20,
        },
        {
            .rule = "a tail that the kind cannot have",
            .text = around.body("(unit 2 @1:1-1:2 tail)"),
            .message = "expected '(', found 'tail'",
            .line = 2,
            .column = 18,
        },
        {
            .rule = "tail behind the clauses",
            .text = around.body("(callDirect (topLevel 0) 0 @1:1-1:2 (typeArgs) tail"),
            .message = "expected '(', found 'tail'",
            .line = 2,
            .column = 48,
        },
        {
            .rule = "a child too many",
            .text = around.body("(int 1 0 @1:1-1:2 (int 2 0 @1:1-1:2))"),
            .message = "int has 1 child, expected 0",
            .line = 2,
            .column = 1,
        },
        {
            .rule = "an arm that belongs to nothing",
            .text = around.body("(block 0 @1:1-1:2 (cleanup) (arm (wildcard 0 @1:1-1:2)"),
            .message = "unknown node 'arm'",
            .line = 2,
            .column = 30,
        },
        {
            .rule = "a child behind the arms",
            .text = around.body("(match 0 @1:1-1:2 (local 0 0 @1:1-1:2) "
                                "(arm (wildcard 0 @1:1-1:2) (int 1 0 @1:1-1:2)) (int 1 0 @1:1-1:2))"),
            .message = "expected 'arm', found 'int'",
            .line = 2,
            .column = 88,
        },
        {
            .rule = "a match without arms",
            .text = around.body("(match 0 @1:1-1:2 (local 0 0 @1:1-1:2))"),
            .message = "match has no arms",
            .line = 2,
            .column = 1,
        },
        {
            .rule = "an arm without a pattern",
            .text = around.body("(match 0 @1:1-1:2 (local 0 0 @1:1-1:2) (arm (guard"),
            .message = "unknown pattern 'guard'",
            .line = 2,
            .column = 46,
        },
        {
            .rule = "an arm without a body",
            .text = around.body("(match 0 @1:1-1:2 (local 0 0 @1:1-1:2) (arm (wildcard 0 @1:1-1:2)))"),
            .message = "expected '(', found ')'",
            .line = 2,
            .column = 66,
        },
        {
            .rule = "two bodies",
            .text = around.body("(match 0 @1:1-1:2 (local 0 0 @1:1-1:2) "
                                "(arm (wildcard 0 @1:1-1:2) (int 1 0 @1:1-1:2) (int 1 0 @1:1-1:2)))"),
            .message = "expected ')', found '('",
            .line = 2,
            .column = 86,
        },
        {
            .rule = "two conditions in a guard",
            .text = around.body("(match 0 @1:1-1:2 (local 0 0 @1:1-1:2) (arm (wildcard 0 @1:1-1:2) "
                                "(guard (bool true 6 @1:1-1:2) (bool true 6 @1:1-1:2)) (int 1 0 @1:1-1:2)))"),
            .message = "expected ')', found '('",
            .line = 2,
            .column = 97,
        },
        {
            .rule = "an unknown pattern",
            .text = around.body("(match 0 @1:1-1:2 (local 0 0 @1:1-1:2) (arm (anything 0 @1:1-1:2)"),
            .message = "unknown pattern 'anything'",
            .line = 2,
            .column = 46,
        },
        {
            .rule = "a lambda of letRec without a name",
            .text = around.body("(letRec 2 @1:1-1:2 (lambda 1 @1:1-1:2"),
            .message = "expected 'rec', found 'lambda'",
            .line = 2,
            .column = 21,
        },
        {
            .rule = "a rec without a name",
            .text = around.body("(letRec 2 @1:1-1:2 (rec 1 (lambda 1 @1:1-1:2"),
            .message = "rec: expected a string, found '('",
            .line = 2,
            .column = 27,
        },
        {
            .rule = "a rec with two lambdas",
            .text = around.body("(letRec 2 @1:1-1:2 (rec 1 \"r\" (unit 2 @1:1-1:2) (unit 2 @1:1-1:2)))"),
            .message = "expected ')', found '('",
            .line = 2,
            .column = 49,
        },
        {
            .rule = "a target of another kind",
            .text = around.body("(callDirect (local 0) 0 @1:1-1:2 (typeArgs))"),
            .message = "callDirect: expected 'topLevel', 'import' or 'builtin', found 'local'",
            .line = 2,
            .column = 14,
        },
        {
            .rule = "an assignment to another kind",
            .text = around.body(R"((assign (builtin "n") 2 @1:1-1:2)"),
            .message = "assign: expected 'local', 'topLevel' or 'import', found 'builtin'",
            .line = 2,
            .column = 10,
        },
        {
            .rule = "an exit to something else",
            .text = around.body("(exitWith (loop 0) 0 @1:1-1:2"),
            .message = "exitWith: expected 'try', found 'loop'",
            .line = 2,
            .column = 12,
        },
        {
            .rule = "an unknown type of a parameter",
            .text = around.body("(lambda 1 @1:1-1:2 (params (1 \"y\" 77)) (captures) (notChecked)"),
            .message = "lambda: unknown type 77",
            .line = 2,
            .column = 35,
        },
        {
            .rule = "a kind of clause as a word",
            .text = around.body("(lambda 1 @1:1-1:2 (params) (captures) (notChecked requires)"),
            .message =
                "lambda: expected one of requires, ensures, where, decreases, invariant, assert, assume, "
                "found 'requires'",
            .line = 2,
            .column = 52,
        },
    });
}

TEST_CASE("TextErrors.marks")
{
    auto const around = TextAround {};
    auto const negate = [&](std::string const& marks) {
        return around.body("(negate 0 @1:1-1:2 (marks " + marks + ") (local 0 0 @1:1-1:2))");
    };
    checkBroken({
        {
            .rule = "no parentheses",
            .text = negate("0 overflow"),
            .message = "negate: expected '(', found '0'",
            .line = 2,
            .column = 27,
        },
        {
            .rule = "no number",
            .text = negate("(overflow)"),
            .message = "negate: expected the number of a mark, found 'overflow'",
            .line = 2,
            .column = 28,
        },
        {
            .rule = "an unknown kind",
            .text = negate("(0 underflow)"),
            .message =
                "negate: expected one of overflow, divisionByZero, index, narrowing, shiftAmount, "
                "negativeExponent, notANumber, unreachable, requires, ensures, invariant, assert, assume, "
                "where, decreases, known, found 'underflow'",
            .line = 2,
            .column = 30,
        },
        {
            .rule = "a number twice",
            .text = negate("(0 overflow) (0 overflow)"),
            .message = "the number of mark 0 is used twice",
            .line = 2,
            .column = 40,
        },
        {
            .rule = "a number missing",
            .text = negate("(1 overflow)"),
            .message = "mark 1 has a number that is too high, the tree has 1 in all",
            .line = 2,
            .column = 27,
        },
        {
            .rule = "a mark missing",
            .text = around.body("(negate 0 @1:1-1:2 (local 0 0 @1:1-1:2))"),
            .message = "missing mark overflow",
            .line = 2,
            .column = 1,
        },
    });
}

// }}}
// {{{ types and declarations

TEST_CASE("TextErrors.types")
{
    auto const around = TextAround {};
    checkBroken({
        {
            .rule = "an unknown word",
            .text = TextAround::onlyTypes("(0 int)"),
            .message = "unknown type 'int'",
            .line = 2,
            .column = 4,
        },
        {
            .rule = "an unknown form",
            .text = TextAround::onlyTypes("(0 (array 0))"),
            .message = "expected the name of a type, found 'array'",
            .line = 2,
            .column = 5,
        },
        {
            .rule = "no type",
            .text = TextAround::onlyTypes("(0)"),
            .message = "expected a type, found ')'",
            .line = 2,
            .column = 3,
        },
        {
            .rule = "no number",
            .text = TextAround::onlyTypes("(i64)"),
            .message = "expected the number of the type, found 'i64'",
            .line = 2,
            .column = 2,
        },
        {
            .rule = "a number twice",
            .text = TextAround::onlyTypes("(0 i64) (0 i32)"),
            .message = "type 0 is defined twice",
            .line = 2,
            .column = 9,
        },
        {
            .rule = "a type twice",
            .text = TextAround::onlyTypes("(0 i64) (1 (list 0)) (2 (list 0))"),
            .message = "type 2 is the same as another type",
            .line = 2,
            .column = 22,
        },
        {
            .rule = "a part that comes later",
            .text = TextAround::onlyTypes("(0 (list 1)) (1 i64)"),
            .message = "list: unknown type 1",
            .line = 2,
            .column = 10,
        },
        {
            .rule = "a type made of itself",
            .text = TextAround::onlyTypes("(0 (list 0))"),
            .message = "list: unknown type 0",
            .line = 2,
            .column = 10,
        },
        {
            .rule = "a part missing",
            .text = TextAround::onlyTypes("(0 i64) (1 (fun 0))"),
            .message = "fun: expected a type, found ')'",
            .line = 2,
            .column = 18,
        },
        {
            .rule = "a part too many",
            .text = TextAround::onlyTypes("(0 i64) (1 (list 0 0))"),
            .message = "expected ')', found '0'",
            .line = 2,
            .column = 20,
        },
        {
            .rule = "a tuple of one",
            .text = TextAround::onlyTypes("(0 i64) (1 (tuple 0))"),
            .message = "type 1 is a tuple with less than two elements",
            .line = 1,
            .column = 1,
        },
        {
            .rule = "a named type without a module",
            .text = TextAround::onlyTypes("(0 (named \"T\"))"),
            .message = "named: expected a string, found ')'",
            .line = 2,
            .column = 14,
        },
        {
            .rule = "a variable without a number",
            .text = TextAround::onlyTypes("(0 (var))"),
            .message = "var: expected a number, found ')'",
            .line = 2,
            .column = 8,
        },
    });
}

TEST_CASE("TextErrors.declarations")
{
    auto const around = TextAround {};
    auto const function = [&](std::string const& parts) {
        return around.declarations("(function 0 \"f\" " + parts);
    };
    checkBroken({
        {
            .rule = "a record without a number of parameters",
            .text = around.declarations(R"((record "" "R" (field "x" 0)))"),
            .message = "record: expected a number, found '('",
            .line = 2,
            .column = 16,
        },
        {
            .rule = "a field without a name",
            .text = around.declarations(R"((record "" "R" 0 (field 0)))"),
            .message = "record: expected a string, found '0'",
            .line = 2,
            .column = 25,
        },
        {
            .rule = "a case in a record",
            .text = around.declarations(R"((record "" "R" 0 (case "C")))"),
            .message = "record: expected 'field', found 'case'",
            .line = 2,
            .column = 19,
        },
        {
            .rule = "a field in a union",
            .text = around.declarations(R"((union "" "U" 0 (field "x" 0)))"),
            .message = "union: expected 'case', found 'field'",
            .line = 2,
            .column = 18,
        },
        {
            .rule = "a field in an opaque type",
            .text = around.declarations(R"((opaque "" "O" 0 (field "x" 0)))"),
            .message = "opaque: expected ')', found '('",
            .line = 2,
            .column = 18,
        },
        {
            .rule = "an empty closedBy",
            .text = around.declarations(R"((opaque "" "O" 0 (closedBy)))"),
            .message = "opaque: expected '(', found ')'",
            .line = 2,
            .column = 27,
        },
        {
            .rule = "two closing functions",
            .text = around.declarations(R"((opaque "" "O" 0 (closedBy (builtin "a") (builtin "b"))))"),
            .message = "opaque: expected ')', found '('",
            .line = 2,
            .column = 42,
        },
        {
            .rule = "a type declared twice",
            .text = around.declarations(R"((opaque "" "O" 0) (opaque "" "O" 0))"),
            .message = "type 'O' is declared twice",
            .line = 1,
            .column = 1,
        },
        {
            .rule = "a value with another number",
            .text = around.declarations("(value 1 \"v\" (type 0) (generics))"),
            .message = "value: has the number 1, expected 0",
            .line = 2,
            .column = 1,
        },
        {
            .rule = "a number twice",
            .text =
                around.declarations(R"((value 0 "v" (type 0) (generics)) (value 0 "w" (type 0) (generics)))"),
            .message = "value: has the number 0, expected 1",
            .line = 2,
            .column = 35,
        },
        {
            .rule = "flags in another order",
            .text = around.declarations("(value 0 \"v\" private mutable (type 0) (generics))"),
            .message = "value: expected '(type', found 'mutable'",
            .line = 2,
            .column = 22,
        },
        {
            .rule = "a value with a body",
            .text = around.declarations("(value 0 \"v\" (type 0) (generics) (unit 2 @1:1-1:2))"),
            .message = "expected ')', found '('",
            .line = 2,
            .column = 34,
        },
        {
            .rule = "a mutable function",
            .text = function("mutable"),
            .message = "function: expected '(type', found 'mutable'",
            .line = 2,
            .column = 17,
        },
        {
            .rule = "another arity",
            .text = function("(type 1) (arity 2) (generics) (params (0 \"x\" 0)) (captures) (notChecked)"),
            .message = "function: arity 2, but the number of params is 1",
            .line = 2,
            .column = 1,
        },
        {
            .rule = "an unknown restriction",
            .text = function("(type 1) (arity 1) (generics (equal))"),
            .message = "function: expected one of comparable, ordered, functionFree, found 'equal'",
            .line = 2,
            .column = 47,
        },
        {
            .rule = "a restriction without its generic",
            .text = function("(type 1) (arity 1) (generics ordered)"),
            .message = "function: expected '(', found 'ordered'",
            .line = 2,
            .column = 46,
        },
        {
            .rule = "clauses in another order",
            .text = function("(arity 1) (type 1)"),
            .message = "function: expected 'type', found 'arity'",
            .line = 2,
            .column = 18,
        },
        {
            .rule = "a function without a body",
            .text = function("(type 1) (arity 1) (generics) (params (0 \"x\" 0)) (captures) (notChecked))"),
            .message = "expected '(', found ')'",
            .line = 2,
            .column = 89,
        },
        {
            .rule = "a function with two bodies",
            .text = function("(type 1) (arity 1) (generics) (params (0 \"x\" 0)) (captures) (notChecked) "
                             "(local 0 0 @1:1-1:2) (unit"),
            .message = "expected ')', found '('",
            .line = 2,
            .column = 111,
        },
        {
            .rule = "a module without a name",
            .text = around.onlyUses("(module m)"),
            .message = "module: expected a string, found 'm'",
            .line = 2,
            .column = 9,
        },
        {
            .rule = "a built-in without an arity",
            .text = around.onlyUses("(builtin \"b\" (type 0) (generics))"),
            .message = "builtin: expected 'arity', found 'generics'",
            .line = 2,
            .column = 24,
        },
        {
            .rule = "marks of a built-in with numbers",
            .text = around.onlyUses("(builtin \"b\" (type 1) (arity 1) (generics) (marks (0 overflow)))"),
            .message =
                "builtin: expected one of overflow, divisionByZero, index, narrowing, shiftAmount, "
                "negativeExponent, notANumber, unreachable, requires, ensures, invariant, assert, assume, "
                "where, decreases, known, found '('",
            .line = 2,
            .column = 51,
        },
        {
            .rule = "a main without clauses",
            .text = around.declarations("(main)"),
            .message = "main: expected '(notChecked', found ')'",
            .line = 2,
            .column = 6,
        },
    });
}

TEST_CASE("TextErrors.rules_of_the_validator")
{
    auto const around = TextAround {};
    SECTION("an unknown local")
    {
        checkBroken({
            {
                .rule = "deep inside",
                .text = around.body("(block 0 @1:1-1:2 (cleanup) (local 8 0 @1:1-1:2))"),
                .message = "unknown local 8",
                .line = 2,
                .column = 29,
            },
        });
    }
    SECTION("all errors are reported")
    {
        auto const errors = errorsOf(around.body("(block 0 @1:1-1:2 (cleanup)\n"
                                                 "  (let 1 \"a\" 2 @1:1-1:2 (local 8 0 @1:1-1:2))\n"
                                                 "  (local 9 0 @1:1-1:2))"));
        REQUIRE(errors.size() == 2);
        CHECK(errors[0].message == "unknown local 8");
        CHECK(errors[0].line == 3);
        CHECK(errors[0].column == 25);
        CHECK(errors[1].message == "unknown local 9");
        CHECK(errors[1].line == 4);
        CHECK(errors[1].column == 3);
    }
    SECTION("an unknown binding")
    {
        auto const errors = errorsOf(around.body("(topLevel 5 0 @1:1-1:2 (typeArgs))"));
        REQUIRE_FALSE(errors.empty());
        CHECK(errors.front().line == 2);
        CHECK(errors.front().column == 1);
    }
}

// }}}
// {{{ damaged golden files

TEST_CASE("TextErrors.a_golden_file_cut_off_at_any_token")
{
    auto const name = GENERATE(from_range(GoldenFiles));
    INFO(name);
    auto const golden = readGolden(name);
    auto const starts = tokenStarts(golden);
    REQUIRE(starts.size() > 50);
    for (auto const start: starts)
    {
        auto const errors = errorsOf(std::string_view { golden }.substr(0, start));
        if (errors.size() == 1 && errors.front().message.ends_with("found the end of the text"))
            continue;
        FAIL_CHECK("cut off at byte " << start << ", " << errors.size() << " errors");
    }
}

TEST_CASE("TextErrors.a_golden_file_without_one_token")
{
    // Some tokens can be missing, such as `private`. Then the text must still be that of a tree.
    auto const name = GENERATE(as<std::string_view> {}, "inc", "Geometry", "cleanup");
    INFO(name);
    auto const golden = readGolden(name);
    auto const starts = tokenStarts(golden);
    auto valid = std::size_t { 0 };
    for (auto const index: std::views::iota(std::size_t { 0 }, starts.size() - 1))
    {
        auto damaged = golden;
        damaged.erase(starts[index], starts[index + 1] - starts[index]);
        auto const tree = fromText(damaged);
        if (!tree)
        {
            CHECK_FALSE(tree.error().empty());
            continue;
        }
        ++valid;
        auto const written = toText(*tree);
        auto const again = fromText(written);
        REQUIRE(again);
        CHECK(toText(*again) == written);
    }
    CHECK(valid < starts.size() / 20);
}

// }}}
