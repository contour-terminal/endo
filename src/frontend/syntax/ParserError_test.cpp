// SPDX-License-Identifier: Apache-2.0
// What the parser says about sources with mistakes, and how it goes on.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/syntax/TestMistake.hpp>
#include <frontend/syntax/TestParser.hpp>

using namespace endo::frontend::syntax;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::IsEmpty;
using testing::isSound;
using testing::Mistake;
using testing::parsed;
using testing::shown;

namespace
{

/// Checks that there is one error, and what it says.
void checkMistake(Mistake const& mistake)
{
    CAPTURE(mistake.source, mistake.line, mistake.column, mistake.message, mistake.hint);
    CHECK_THAT(testing::differenceFrom(mistake), Catch::Matchers::IsEmpty());
}

} // namespace

TEST_CASE("Mistakes with a message of their own", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "let x = 1\nprint \"Hello, $name\"", 2, 15, "use $\"Hello, {name}\"", "\\$" },
        { "f \"${a} {b} \\\"c\\\"\"", 1, 4, "use $\"{a} {{b}} \\\"c\\\"\"", "" },
        { "f \"a $(date)\"\ng", 1, 6, "'$(…)' is not available in files", "(& date)?" },
        { "f $HOME", 1, 3, "'$HOME' is not available in files", "env \"HOME\"" },
        { "f $1", 1, 3, "'$1' is not available in files", "'args'" },
        { "f `date`", 1, 3, "backticks are not available in files", "(& date)?" },
        { "return 1", 1, 1, "'return' is not available in files", "the last expression" },
        { "let f x =\n    return 1\nf 1", 2, 5, "'return' is not available in files", "" },
        { "let f x =\n\tlet y = x\n\ty\nf 1", 2, 1, "use spaces for indentation", "" },
        { "let x=5", 1, 5, "'x=5' is read as one word", "put spaces around the '='" },
        { "f xs@ys", 1, 3, "'xs@ys' is read as one word", "put spaces around the '@'" },
        { "f 5kg", 1, 4, "'kg' is not a unit", "KB" },
        { "f 0x", 1, 3, "the number '0x' is not complete", "" },
        { "let x' = 1", 1, 6, "names cannot have a '", "write x2, or another name" },
        { "let f a' = a' + 1", 1, 8, "names cannot have a '", "write a2, or another name" },
        { "f 'abc\ng", 1, 3, "the string that starts here is not closed", "" },
        { "f \"abc\ng", 1, 3, "the string that starts here is not closed", "" },
        { "f $\"abc{x}\ng", 1, 3, "the string that starts here is not closed", "" },
        { "f 1\n(* abc\ng", 2, 1, "the comment that starts here is not closed", "'*)'" },
        { "f (1\n(* abc\ng", 2, 1, "the comment that starts here is not closed", "'*)'" },
        { "$\"a{$\"b\"}\"", 1, 5, "an interpolated string cannot stand inside", "'let'" },
        { "f \xFF", 1, 3, "not valid UTF-8", "" },
        { "f a\u00A0b", 1, 3, "the character U+00A0", "" },
        { "f 1 = 2", 1, 5, "expected the end of the statement, but found '='", "'x == …' compares" },
        { "f x <- 1", 1, 1, "the left side of '<-' cannot be changed", "let mut" },
        { "let mutable x = 1", 1, 5, "'mutable'", "write 'let mut'" },
        { "let mutable x: i64 = 1", 1, 5, "'mutable'", "write 'let mut'" },
        { "let export mutable X = 1", 1, 12, "'mutable'", "write 'let mut'" },
        { "let private mutable x = 1", 1, 13, "'mutable'", "write 'let mut'" },
        { "let mutable (a, b) = 1", 1, 5, "'mutable'", "write 'let mut'" },
        { "let mutable [a; b] = 1", 1, 5, "'mutable'", "write 'let mut'" },
        { "let mutable { a = b } = 1", 1, 5, "'mutable'", "write 'let mut'" },
        { "let as = 1", 1, 5, "'as' is a reserved word", "choose another name" },
        { "let f (as: i64) = 1", 1, 8, "'as' is a reserved word", "choose another name" },
        { "fun as -> 1", 1, 5, "'as' is a reserved word", "choose another name" },
        { "type as = i64", 1, 6, "'as' is a reserved word", "choose another name" },
        { "let use = 3", 1, 5, "expected a name, but found 'use'", "'use' is a word of the language" },
        { "let mut = 1", 1, 5, "expected a name, but found 'mut'", "'mut' is a word of the language" },
        { "let private = 1", 1, 5, "expected a name, but found 'private'", "choose another name" },
        { "let rec: i64 = 1", 1, 5, "expected a name, but found 'rec'", "choose another name" },
        { "let mut use = 1", 1, 9, "expected a name, but found 'use'", "choose another name" },
        { "let true = 1", 1, 5, "expected a name, but found 'true'", "'true' is a word of the language" },
        { "let ref = 1", 1, 5, "expected a name, but found 'ref'", "'ref' is a word of the language" },
        { "let f ref = 1", 1, 7, "expected a name, but found 'ref'", "choose another name" },
        { "fun (ref: i64) -> 1", 1, 6, "expected a name, but found 'ref'", "choose another name" },
        { "x + as", 1, 5, "'as' is a reserved word", "choose another name" },
        { "let mut use x = 1", 1, 9, "'use' cannot follow", "" },
        { "xs.[0]", 1, 4, "expected the name of a field, but found '['", "xs[i]" },
        { "x ^ 2", 1, 3, "but found '^'", "'**'" },
    })));
}

TEST_CASE("Text with two meanings", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "-2 ** 2", 1, 1, "'-2 ** 2' has two meanings", "write (-2) ** 2 or -(2 ** 2)" },
        { "-x ** 2", 1, 1, "'-x ** 2' has two meanings", "write (-x) ** 2 or -(x ** 2)" },
        { "3 * -xs.length ** n", 1, 5, "has two meanings", "write (-xs.length) ** n or -(xs.length ** n)" },
        { "-1.5 ** 2 ** 3", 1, 1, "has two meanings", "write (-1.5) ** 2 ** 3 or -(1.5 ** 2 ** 3)" },
        { "- f 1 ** 2", 1, 1, "has two meanings", "write (- f 1) ** 2 or -(f 1 ** 2)" },
        // What is too long to show has a name in its place.
        { "-x ** (1 +\n    2)", 1, 1, "'-x ** n' has two meanings", "write (-x) ** n or -(x ** n)" },
        { "[1, 2; 3]", 1, 6, "separated by ';' or by ',', not by both", "write [1; 2; 3] or [(1, 2); 3]" },
        { "[1; 2, 3]", 1, 6, "not by both", "write [1; 2; 3] or [1; (2, 3)]" },
        { "[a, b; c, d; e]", 1, 6, "not by both", "write [a; b; c; d; e] or [(a, b); (c, d); e]" },
        { "[\"ä\", f x; 3]", 1, 10, "not by both", "write [\"ä\"; f x; 3] or [(\"ä\", f x); 3]" },
        { "[1, 2;]", 1, 6, "not by both", "write [1; 2] or [(1, 2)]" },
        { "[f (1 +\n    2), 2; 3]", 2, 10, "not by both", "write [a; b; c] or [(a, b); c]" },
    })));
}

TEST_CASE("A dollar sign in a string has to be meant", "[frontend][parser]")
{
    constexpr auto Text = std::string_view { "\\$" };
    checkMistake(GENERATE_COPY(values<Mistake>({
        { "\"a $@\"", 1, 4, "'$@' is not replaced in this string", "'args'" },
        { "\"$*\"", 1, 2, "'$*' is not replaced in this string", Text },
        { "\"$#\"", 1, 2, "'$#' is not replaced in this string", "'args'" },
        { "\"a\n$1\"", 2, 1, "'$1' is not replaced in this string", "'args'" },
        { "\"$1a\"", 1, 2, "'$1' is not replaced in this string", Text },
        { "\"$?\"", 1, 2, "'$?' is only available at the prompt", Text },
        { "\"$$\"", 1, 2, "'$$' is not available", Text },
        { "\"$!\"", 1, 2, "'$!' is not available", Text },
        { "\"$(date)\"", 1, 2, "'$(…)' is not available in files", "$\"…{(& date)?}…\"" },
        { "\"${A:-b}\"", 1, 2, "'${…}' is not available in files", "$\"…{name}…\"" },
        { "\"${}\"", 1, 2, "'${…}' is not available in files", Text },
        { "\"${\"", 1, 2, "'${…}' is not available in files", Text },
        { "\"`date`\"", 1, 2, "backticks are not available in files", "$\"…{(& date)?}…\"" },
        { "\"\\\\$@\"", 1, 4, "'$@' is not replaced in this string", "" },
        { "\"a\\$b `$c $d\"", 1, 7, "backticks are not available in files", "\\`" },
        { "\"\\$a $b\"", 1, 6, "use $\"\\$a {b}\"", "" },
        { "match x with | \"$@\" -> 1", 1, 17, "'$@' is not replaced in this string", "" },
        { "$\"a $name {x}\"", 1, 5, "'$name' is not replaced in this string", "write {name}" },
        { "$\"{x} $name\"", 1, 7, "'$name' is not replaced in this string", Text },
        { "$\"a\n $_x\"", 2, 2, "'$_x' is not replaced in this string", "write {_x}" },
        { "$\"${x}\"", 1, 3, "'${…}' is not available in files", "write {x}" },
        { "$\"a${x + 1}\"", 1, 4, "'${…}' is not available in files", "\\${" },
        { "$\"${{x}}\"", 1, 3, "'${…}' is not available in files", "\\${" },
        { "$\"$(date)\"", 1, 3, "'$(…)' is not available in files", "write {(& date)?}" },
        { "$\"$@\"", 1, 3, "'$@' is not replaced in this string", "'args'" },
        { "$\"$*\"", 1, 3, "'$*' is not replaced in this string", "'args'" },
        { "$\"$#\"", 1, 3, "'$#' is not replaced in this string", "'args'" },
        { "$\"a `date`\"", 1, 5, "backticks are not available in files", "write {(& date)?}" },
        { "$\"$$x\"", 1, 4, "'$x' is not replaced in this string", "" },
        { "$\"\\\\$x\"", 1, 5, "'$x' is not replaced in this string", "" },
        { "$\"{f \"$x\"}\"", 1, 7, "'$x' is not replaced in this string", "" },
        { "$\"{& a $\"b\"}\"", 1, 8, "an interpolated string cannot stand inside", "" },
        { "& a $\"$x\"", 1, 7, "'$x' is not replaced in this string", "" },
    })));
}

TEST_CASE("A backslash in a string starts an escape", "[frontend][parser]")
{
    constexpr auto Single = std::string_view { "write \\\\ for a backslash" };
    checkMistake(GENERATE_COPY(values<Mistake>({
        { R"("a\d")", 1, 3, "'\\d' is no escape", "write \\\\d for a backslash" },
        { R"($"a\d {x}")", 1, 4, "'\\d' is no escape", "write \\\\d for a backslash" },
        { R"($"{x}\d")", 1, 6, "'\\d' is no escape", "write \\\\d for a backslash" },
        { "\"\u00E9\n \\\u00E9\"", 2, 2, "'\\\u00E9' is no escape", "write \\\\\u00E9 for a backslash" },
        { R"("\{")", 1, 2, "'\\{' is no escape", "write \\\\{ for a backslash" },
        { R"("\d \w $x")", 1, 2, "'\\d' is no escape", "" },
        { R"("$x \d")", 1, 2, "'$x' is not replaced in this string", "" },
        { R"(match x with | "\d" -> 1)", 1, 17, "'\\d' is no escape", "" },
        { R"(& grep "\d+" a)", 1, 9, "'\\d' is no escape", "write \\\\d for a backslash" },
        { R"(($"\u{41}b", $"\d"))", 1, 16, "'\\d' is no escape", "" },
        { "($\"\\u{41}\n\\u{42}\", $\"\\d\")", 2, 12, "'\\d' is no escape", "" },
        { "\"a\\\nb\"", 1, 3, "a single '\\' is no escape", Single },
        { "\"\\\u200B\"", 1, 2, "a single '\\' is no escape", Single },
        { "\"\\\xFF\"", 1, 2, "a single '\\' is no escape", Single },
    })));
}

TEST_CASE("The hint for an escape of other languages shows the character", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { R"("don\'t")", 1, 5, R"('\'' is no escape)", "write ' without a backslash" },
        { R"($"\'{x}")", 1, 3, R"('\'' is no escape)", "write ' without a backslash" },
        { R"("\e[0m")", 1, 2, "", R"(write \u{1b} for this character, or \\e for a backslash)" },
        { R"("\033[0m")", 1, 2, "", R"(write \u{1b} for this character, or \\0 for a backslash)" },
        { R"("\x1b{x")", 1, 2, "", R"(write \u{1b} for this character, or \\x for a backslash)" },
        { R"("\0")", 1, 2, "", R"(write \u{0} for this character)" },
        { R"("\08")", 1, 2, "", R"(write \u{0} for this character)" },
        { R"("\x41")", 1, 2, "", "write A for this character" },
        { R"("\x4g")", 1, 2, "", R"(write \u{4} for this character)" },
        { R"("\x0a")", 1, 2, "", R"(write \n for this character)" },
        { R"("\x20")", 1, 2, "", R"(write \u{20} for this character)" },
        { R"($"\x7b")", 1, 3, "", "write {{ for this character" },
        { R"("\a\b")", 1, 2, "", R"(write \u{7} for this character)" },
        { R"("\bword\b")", 1, 2, "", R"(write \u{8} for this character, or \\b for a backslash)" },
        // Some languages mean a byte, others a character.
        { R"("\xe9")", 1, 2, "", R"(write \\x for a backslash)" },
        { R"("\xgg")", 1, 2, "", R"(write \\x for a backslash)" },
        { R"("\x")", 1, 2, "", R"(write \\x for a backslash)" },
        { R"("C:\dir\x41")", 1, 4, "", R"(write C:\\dir\\x41 for this path)" },
    })));
}

TEST_CASE("An address without quotes gets them in the hint", "[frontend][parser]")
{
    constexpr auto Found = std::string_view { "but found ':'" };
    checkMistake(GENERATE_COPY(values<Mistake>({
        { "fetch https://x.org", 1, 12, Found, R"(write fetch "https://x.org")" },
        { "let x = fetch https://x.org/a?b=1&c=2", 1, 20, Found, R"(write fetch "https://x.org/a?b=1&c=2")" },
        { "(fetch https://x.org)", 1, 13, Found, R"(write fetch "https://x.org")" },
        { "(fetch https://x.org, 1)", 1, 13, Found, R"(write fetch "https://x.org")" },
        { "[fetch https://x.org; y]", 1, 13, Found, R"(write fetch "https://x.org")" },
        { "let x = https://x.org", 1, 14, Found, R"(write "https://x.org")" },
        { "if a then https://x.org", 1, 16, Found, R"(write "https://x.org")" },
        { "File.exists file://x", 1, 17, Found, R"(write "file://x")" },
        { "curl https://x.org",
          1,
          11,
          Found,
          R"(write curl "https://x.org"; a program needs a '&' in front of its name)" },
        { "fetch https://x.org/$y", 1, 12, Found, R"(write fetch $"https://x.org/)" },
        { "fetch https://x.org/(y)", 1, 12, Found, R"(write fetch "…")" },
        { "print a:b", 1, 8, Found, "" },
    })));
    auto const result = parsed(std::format("fetch https://{}", std::string(100, 'x')));
    REQUIRE(result.diagnostics.size() == 1);
    CHECK(result.diagnostics.front().hint == R"(write fetch "…")");
    CHECK(parsed("print a:b").diagnostics.front().hint.empty());
}

TEST_CASE("The hint for an address names only what can be a function", "[frontend][parser]")
{
    constexpr auto Program = std::string_view { "; a program needs a '&' in front of its name" };
    auto const [source, hint, note] =
        GENERATE_COPY(table<std::string_view, std::string_view, std::string_view>({
            { "git clone https://x.org/a.git", R"(write "https://x.org/a.git")", Program },
            { "let x = git clone -q https://x.org/a.git", R"(write "https://x.org/a.git")", Program },
            { "git \"a\" clone https://x.org", R"(write "https://x.org")", Program },
            { "let x = git clone https://x.org", R"(write "https://x.org")", Program },
            { "git fetch https://x.org", R"(write "https://x.org")", Program },
            { "curl https://x.org", R"(write curl "https://x.org")", Program },
            { "fetch https://x.org -o y", R"(write fetch "https://x.org")", Program },
            { "fetch https://x.org y", R"(write fetch "https://x.org")", Program },
            { "fetch ./x -o y", R"(write fetch "./x")", Program },
            { "trim http://x.org/a,b", R"(write trim "http://x.org/a,b")", "" },
            { "(trim http://x.org/a,b, 1)", R"(write trim "http://x.org/a,b")", "" },
            { "fetch https://x.org |> f", R"(write fetch "https://x.org")", "" },
            { "fetch https://x.org // c", R"(write fetch "https://x.org")", "" },
            { "fetch https://x.org == y", R"(write fetch "https://x.org")", "" },
            { "if a then fetch https://x.org else b", R"(write fetch "https://x.org")", "" },
            { "let x = y |> f (fetch https://x.org)", R"(write fetch "https://x.org")", "" },
            { "let x = https://x.org", R"(write "https://x.org")", "" },
        }));
    CAPTURE(source);
    auto const result = parsed(source);
    REQUIRE(result.diagnostics.size() == 1);
    CHECK(result.diagnostics.front().hint == std::format("{}{}", hint, note));
}

TEST_CASE("A path behind a function of the library needs quotes", "[frontend][parser]")
{
    constexpr auto Quotes = std::string_view { "is a function, and a text behind it needs quotes" };
    checkMistake(GENERATE_COPY(values<Mistake>({
        { "println ./a", 1, 1, Quotes, R"(write println "./a")" },
        { "println /etc/passwd", 1, 1, Quotes, R"(write println "/etc/passwd")" },
        { "print *.txt", 1, 1, Quotes, R"(write print "*.txt")" },
        { "println ~/x", 1, 1, Quotes, R"(write println $"{env "HOME" ?| "default"}/x")" },
        { "let f () =\n    fetch ../x", 2, 5, Quotes, R"(write fetch "../x")" },
        { "ls ./a", 1, 1, "commands in files start with '&'", "" },
        { "fetch --long", 1, 1, "commands in files start with '&'", "" },
        { "cat ./a", 1, 1, "commands in files start with '&'", "" },
    })));
}

TEST_CASE("The hint for a path of Windows shows all of it", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { R"("C:\dir\new")", 1, 4, "'\\d' is no escape", R"(write C:\\dir\\new for this path)" },
        { R"("in C:\new\dir now")", 1, 11, "'\\d' is no escape", R"(write C:\\new\\dir for this path)" },
        { R"("C:\\a\dir")", 1, 7, "'\\d' is no escape", R"(write C:\\a\\dir for this path)" },
        { R"("\\server\share")", 1, 10, "'\\s' is no escape", R"(write \\\\server\\share for this path)" },
        { R"("\"C:\dir\"")", 1, 6, "'\\d' is no escape", R"(write C:\\dir for this path)" },
        { R"("'C:\dir'")", 1, 5, "'\\d' is no escape", R"(write C:\\dir for this path)" },
        { R"("C:\users\x")", 1, 4, "'\\u' is no escape", R"(write C:\\users\\x for this path)" },
        { R"($"C:\dir\{x}\new")", 1, 5, "'\\d' is no escape", R"(write C:\\dir\\{x}\\new for this path)" },
        { R"($"C:\dir\{f "a"}")", 1, 5, "'\\d' is no escape", R"(write \\d for a backslash)" },
        { R"("C:\dir\$x")", 1, 4, "'\\d' is no escape", R"(write \\d for a backslash)" },
        { R"("ab:\dir")", 1, 5, "'\\d' is no escape", R"(write \\d for a backslash)" },
    })));
}

TEST_CASE("The hint for a long path of Windows shows only the escape", "[frontend][parser]")
{
    auto const source = std::format(R"("C:\dir{}\x")", std::string(100, 'a'));
    checkMistake(
        { .source = source, .line = 1, .column = 4, .message = "", .hint = R"(write \\d for a backslash)" });
}

TEST_CASE("Mistakes in the code point of a character", "[frontend][parser]")
{
    constexpr auto Digits = std::string_view { R"(one to six hexadecimal digits, as in \u{e9})" };
    checkMistake(GENERATE_COPY(values<Mistake>({
        { R"("a\u")", 1, 3, "'\\u' is no escape", "as in \\u{e9}, or \\\\u for a backslash" },
        { R"("\u0041")", 1, 2, "'\\u' is no escape", "as in \\u{e9}, or \\\\u for a backslash" },
        { R"("\u{}")", 1, 2, "no digits", Digits },
        { R"("\u{0000041}")", 1, 2, "more than six digits", Digits },
        { R"("\u{4g}")", 1, 2, "'g' is no hexadecimal digit", Digits },
        { R"("\u{+41}")", 1, 2, "'+' is no hexadecimal digit", Digits },
        { "\"\\u{\u200B}\"", 1, 2, R"('\u{200b}' is no hexadecimal digit)", Digits },
        { R"("\u{41")", 1, 2, "a '}' is missing", "write \\u{41}" },
        { R"("\u{41 b} c")", 1, 2, "a '}' is missing", "write \\u{41}" },
        { R"("\u{")", 1, 2, "a '}' is missing", Digits },
        { R"("\u{d800}")", 1, 2, "'\\u{d800}' is no character", "d800 to dfff" },
        { R"("\u{DFFF}")", 1, 2, "'\\u{DFFF}' is no character", "d800 to dfff" },
        { R"("\u{110000}")", 1, 2, "'\\u{110000}' is no character", "\\u{10ffff}" },
        { R"("\u{} \u{} \d")", 1, 2, "no digits", "" },
        { R"($"\u {x}")", 1, 3, "'\\u' is no escape", "" },
        { R"($"\u{}")", 1, 3, "no digits", Digits },
        { R"($"\u{}{x}\u{41}")", 1, 3, "no digits", Digits },
        { R"($"\u{{41}}")", 1, 3, "'{' is no hexadecimal digit", Digits },
        { R"($"\u{41")", 1, 3, "a '}' is missing", "write \\u{41}" },
        { R"($"\u{")", 1, 3, "a '}' is missing", Digits },
        { R"($"\u{{x}")", 1, 3, "'{' is no hexadecimal digit", Digits },
        { R"($"\u{41{x}")", 1, 3, "a '}' is missing", "write \\u{41}" },
        { R"($"\u{zz 'a' {x}")", 1, 3, "a '}' is missing", Digits },
        { R"($"{x}\u{d800}")", 1, 6, "'\\u{d800}' is no character", "" },
    })));
}

TEST_CASE("A string with a wrong escape still has a value", "[frontend][parser]")
{
    auto const [source, expected] = GENERATE(values<std::pair<std::string_view, std::string_view>>({
        { R"("a\d\n")", R"("a\\d\n")" },
        { R"("a\u{110000}b")", "\"a\uFFFDb\"" },
        { R"("a\u{}b")", "\"a\uFFFDb\"" },
        { R"("a\u{41")", "\"a\uFFFD\"" },
        { R"("a\u")", R"("a\\u")" },
        { R"($"a\u{41{x}")", "(interpolate \"a\uFFFD\" x)" },
        { R"($"a\u{{x}}b")", "(interpolate \"a\uFFFD{x}b\")" },
    }));
    auto const result = parsed(source);
    CAPTURE(source);
    CHECK(result.diagnostics.size() == 1);
    CHECK(print(result.file) == expected);
}

TEST_CASE("Hints escape what cannot be seen", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { R"("\u{7}\u{1b}\n$b")", 1, 15, R"(use $"\u{7}\u{1b}\n{b}")", "" },
        { R"("\u{0}\u{7f}\u{9f}\u{a0}$b")", 1, 25, "use $\"\\u{0}\\u{7f}\\u{9f}\u00A0{b}\"", "" },
        { R"("\u{202e}{$b")", 1, 11, R"(use $"\u{202e}{{{b}")", "" },
        { R"("\u{200b}$b")", 1, 10, R"(use $"\u{200b}{b}")", "" },
        { R"("\u{feff}\u{2060}$b")", 1, 18, R"(use $"\u{feff}\u{2060}{b}")", "" },
        { "& a $'\x07'", 1, 5, "", R"("\u{7}")" },
    })));
}

TEST_CASE("Something is missing", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "let f (x: int, y: int) = x",
          1,
          14,
          "expected ')'",
          "in parentheses of its own: (x: i64) (y: i64)" },
        { "{ name: \"a\" }", 1, 7, "expected '='", "name = \"a\"" },
        { "{ r with name: 1 }", 1, 14, "expected '='", "name = \"a\"" },
        // if
        { "if a b\nf",
          1,
          7,
          "expected 'then' after the condition of the 'if' at 1:1, but found the end of the line",
          "" },
        { "if a = 1 then b",
          1,
          6,
          "expected 'then' after the condition of the 'if' at 1:1, but found '='",
          "'=='" },
        { "if then b", 1, 4, "expected an expression after 'if', but found 'then'", "" },
        { "if a then\nf", 1, 10, "expected a body after the 'then' of the 'if' at 1:1", "further right" },
        { "if a then b else",
          1,
          17,
          "expected a body after the 'else' of the 'if' at 1:1, but found the end of the file",
          "" },
        { "if a then b elif c d", 1, 21, "expected 'then' after the condition of the 'elif' at 1:13", "" },
        { "else b", 1, 1, "expected an expression, but found 'else'", "" },
        // match and try
        { "match x\n| 1 -> 2",
          1,
          8,
          "expected 'with' after the value of the 'match' at 1:1, but found the end of the line",
          "" },
        { "match x with\nf", 1, 13, "expected '| pattern -> value' for the 'match' at 1:1", "" },
        { "match x with | 1 2",
          1,
          18,
          "expected '->' after the pattern of the '|' at 1:14, but found '2'",
          "" },
        { "match x with | 1 => 2", 1, 18, "expected '->' after the pattern", "not '=' or '=>'" },
        { "match x with | 1 when a = 2", 1, 25, "expected '->' after the condition of the '|' at 1:14", "" },
        { "match x with | -> 2", 1, 16, "expected a name or pattern, but found '->'", "" },
        { "match x with | 1 ->\nf", 1, 20, "expected a body after the '->' of the '|' at 1:14", "" },
        { "try a\nf", 1, 6, "expected 'with' or 'finally' after the body of the 'try' at 1:1", "" },
        // definitions
        { "let x 5", 1, 7, "expected '=' after the name in the 'let' at 1:1, but found '5'", "" },
        { "let x\nf",
          1,
          6,
          "expected '=' after the name in the 'let' at 1:1, but found the end of the line",
          "" },
        { "let x =\nf", 1, 8, "expected a body after the '=' of the 'let' at 1:1", "" },
        { "let = 5", 1, 5, "expected a name or pattern, but found '='", "" },
        { "let type = 5", 1, 5, "expected a name, but found 'type'", "choose another name" },
        { "let f (x = 5", 1, 10, "expected ')' to close the '(' at 1:7, but found '='", "" },
        { "let f (x: ) = 5", 1, 11, "expected a type, but found ')'", "" },
        { "f (let x = 5)", 1, 13, "expected 'in' after the 'let' at 1:4, but found ')'", "" },
        // lambdas and loops
        { "fun -> 1", 1, 5, "expected a parameter behind the 'fun' at 1:1", "fun () -> value" },
        { "fun x = 1", 1, 7, "expected '->' after the parameters of the 'fun' at 1:1", "" },
        { "while a\n    b\nc", 1, 8, "expected 'do' after the condition of the 'while' at 1:1", "" },
        { "for x xs do b", 1, 7, "expected 'in' after the name in the 'for' at 1:1, but found 'xs'", "" },
        { "for x in xs\nb", 1, 12, "expected 'do' after the list in the 'for' at 1:1", "" },
        { "a + while b do c",
          1,
          5,
          "expected an expression after '+', but found 'while'",
          "a statement, not a value" },
        // brackets
        { "f (a + b\nlet g = 1",
          1,
          9,
          "expected ')' to close the '(' at 1:3, but found the end of the line",
          "" },
        { "f (a + b", 1, 9, "expected ')' to close the '(' at 1:3, but found the end of the file", "" },
        { "f (a]", 1, 5, "expected ')' to close the '(' at 1:3, but found ']'", "" },
        { "f a)", 1, 4, "expected the end of the statement, but found ')'", "" },
        { "[1 2)", 1, 5, "expected ']' to close the '[' at 1:1, but found ')'", "separated by ';'" },
        { "xs[1; 2]", 1, 5, "expected ']' to close the '[' at 1:3, but found ';'", "a space before" },
        { "[for x in xs x]", 1, 15, "expected '->' after the list in the 'for' at 1:2", "" },
        { "{}", 1, 1, "there is nothing between the braces", "()" },
        { "{ a = 1, b = 2 }",
          1,
          8,
          "expected '}' to close the '{' at 1:1, but found ','",
          "separated by ';'" },
        { "{ a = }", 1, 7, "expected an expression after '=', but found '}'", "" },
        { "{ r with }", 1, 10, "expected a field in the '{' at 1:1, but found '}'", "" },
        { "{ let x = 1\nlet y = 2",
          1,
          12,
          "expected '}' to close the '{' at 1:1, but found the end of the line",
          "" },
        { "$\"a{b\"", 1, 6, "the string that starts here is not closed", "'}' is missing" },
        { "$\"a{}\"", 1, 5, "expected an expression after '{', but found '}'", "" },
        { "seq [1]", 1, 5, "expected '{' after the 'seq' at 1:1, but found '['", "" },
        // operators
        { "a +\nb", 1, 4, "expected an expression after '+', but found the end of the line", "" },
        { "a + * b", 1, 5, "expected an expression after '+', but found '*'", "" },
        { "a.", 1, 3, "expected the name of a field, but found the end of the file", "" },
        // layout
        { "let f x =\n        a\n    b\nf 1",
          3,
          5,
          "the indentation of this line matches no statement above it",
          "" },
        { "let f x =\n    let y = 1\n      let z = 2\n    y\nf 1",
          3,
          7,
          "indented further than the statement above it",
          "" },
    })));
}

TEST_CASE("A missing 'then' or 'do' is reported where the condition ends", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "while x < 5\n    x <- x + 1",
          1,
          12,
          "expected 'do' after the condition of the 'while' at 1:1",
          "" },
        { "while x < 5\nx <- x + 1", 1, 12, "expected 'do' after the condition of the 'while' at 1:1", "" },
        { "while x < 5\n    let y = 1\n    f y",
          1,
          12,
          "expected 'do' after the condition of the 'while'",
          "" },
        { "if x < 5\n    x <- 1", 1, 9, "expected 'then' after the condition of the 'if' at 1:1", "" },
        { "if x < 5\n    f x\nelse g", 1, 9, "expected 'then' after the condition of the 'if' at 1:1", "" },
        { "if a then b\nelif x\n    y <- 1",
          2,
          7,
          "expected 'then' after the condition of the 'elif' at 2:1",
          "" },
        { "for x in xs\n    y <- x", 1, 12, "expected 'do' after the list in the 'for' at 1:1", "" },
        { "match x\n| 1 -> a", 1, 8, "expected 'with' after the value of the 'match' at 1:1", "" },
        { "match x, y\n| _ -> a", 1, 11, "expected 'with' after the value of the 'match' at 1:1", "" },
        { "while x < 5 x <- 1",
          1,
          15,
          "expected 'do' after the condition of the 'while' at 1:1, but found '<-'",
          "" },
        { "while x <- 5 do f",
          1,
          9,
          "expected 'do' after the condition of the 'while' at 1:1, but found '<-'",
          "" },
        // An operator at the start of a line continues the condition.
        { "while a\n  && b\n    x <- 1",
          2,
          7,
          "expected 'do' after the condition of the 'while' at 1:1",
          "" },
        { "while f a\n    b\n    && c\n    x <- 1", 3, 9, "expected 'do' after the condition of", "" },
        { "if xs\n   |> isEmpty\n    f x", 2, 14, "expected 'then' after the condition of", "" },
        // The condition of the inner `if` is complete.
        { "while (if a\n  b then c)\n    x <- 1",
          2,
          12,
          "expected 'do' after the condition of the 'while' at 1:1",
          "" },
    })));
}

TEST_CASE("A condition can go on in the next line", "[frontend][parser]")
{
    auto const* const source =
        GENERATE("while f a\n    b do c", "if a\n    && b then c", "match a |>\n    f with | _ -> 1");
    CAPTURE(source);
    CHECK_THAT(parsed(source).diagnostics, IsEmpty());
}

TEST_CASE("Lines and arms that fit nowhere", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "let r = match a with\n        | 0 -> b\n    | _ -> c",
          3,
          5,
          "this arm is in the column of no arm above it",
          "same column" },
        { "match a with\n| 0 ->\n    let r = match b with\n            | 1 -> c\n        | 2 -> d",
          5,
          9,
          "this arm is in the column of no arm above it",
          "same column" },
        { "xs\n@ ys", 2, 1, "a line that starts with '@' in this column continues nothing", "indent it" },
        { "x\n:: ys", 2, 1, "a line that starts with '::' in this column continues nothing", "indent it" },
        { "let f x =\n    xs\n    @ ys",
          3,
          5,
          "a line that starts with '@' in this column continues nothing",
          "indent it" },
        { "let f x =\n    a\n    == b\nf", 3, 5, "a line that starts with '==' in this column", "indent it" },
        { "let r =\n    xs\n|> f", 3, 1, "a line that starts with '|>' in this column", "indent it" },
        { "while a do f\n|> g", 2, 1, "a line that starts with '|>' in this column", "indent it" },
        { "while a do\n    f\n|> g", 2 + 1, 1, "a line that starts with '|>' in this column", "indent it" },
    })));
}

TEST_CASE("Indented lines with an operator behind a body on the line", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "while p do f\n    |> g", 2, 5, "a 'while' has no value", "put the body on lines of its own" },
        { "let h x =\n    while p do f\n      |> g\n    x", 3, 7, "a 'while' has no value", "of its own" },
        { "for x in xs do f\n    && g", 2, 5, "a 'for' has no value", "put the body on lines of its own" },
        { "if a then b\n    |> f\nelse c", 2, 5, "this line belongs to the whole 'if'", "lines of its own" },
        { "if a then b\n|> f\nelse c", 2, 1, "this line belongs to the whole 'if'", "lines of its own" },
        { "if q then\n    if a then b\n      |> f\n    else c",
          3,
          7,
          "whole 'if', but the 'else' at 4:5",
          "" },
        { "let r =\n    if a then b\n      |> f\n    elif c then d",
          3,
          7,
          "this line belongs to the whole 'if', but the 'elif' at 4:5 still belongs to it",
          "lines of its own" },
        // In brackets, the line applies to everything in them.
        { "(if a then b\n    && c\n else d)", 2, 5, "whole 'if', but the 'else' at 3:2", "of its own" },
        { "(if a then\n    b\n   && c\n elif d then e)", 3, 4, "whole 'if', but the 'elif'", "" },
        { "(match a with\n | A -> b\n        && c\n | B -> d)",
          3,
          9,
          "this line belongs to the whole 'match', but the '|' at 4:2 still belongs to it",
          "put the body on lines of its own" },
        { "match a with\n| A -> b\n       && c\n| B -> d",
          3,
          8,
          "this line belongs to the whole 'match', but the '|' at 4:1 still belongs to it",
          "put the body on lines of its own" },
        { "(try a with\n | A -> b\n        && c\n | B -> d)", 3, 9, "belongs to the whole 'try'", "" },
        { "(fun x -> while a do b\n   |> c)", 2, 4, "a 'while' has no value", "of its own" },
        { "(fun x ->\n   while a do b\n   |> c)", 3, 4, "a 'while' has no value", "" },
        { "(fun x ->\n   for y in x do\n       b\n     |> c)", 4, 6, "a 'for' has no value", "" },
    })));
}

TEST_CASE("A line in brackets beside one with an operator", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "(a\n |> f\n b)", 3, 2, "not further right than the one that starts with '|>' at 2:2", "indent" },
        { "(a\n   && b\n c)", 3, 2, "not further right than the one that starts with '&&' at 2:4", "" },
        { "(a\n && b\n == c)", 3, 2, "not further right than the one that starts with '&&' at 2:2", "" },
        { "(if a then b else c\n   |> f\n   d)", 3, 4, "that starts with '|>' at 2:4", "" },
        { "(match a with | _ -> b\n   |> f\n  d)", 3, 3, "that starts with '|>' at 2:4", "" },
        { "(lazy a\n   |> f\n   d)", 3, 4, "that starts with '|>' at 2:4", "" },
        { "(fun x -> x\n   |> f\n   d)", 3, 4, "that starts with '|>' at 2:4", "" },
        { "import as", 1, 8, "'as' is a reserved word", "" },
        { "module as = 1", 1, 8, "'as' is a reserved word", "" },
        { "fun x as -> 1", 1, 7, "'as' is a reserved word", "" },
    })));
}

TEST_CASE("Characters that look like others or like nothing", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "print \u201Chello\u201D",
          1,
          7,
          "the character '\u201C' has no meaning here",
          "use straight quotes" },
        { "print \u201Chello world\u201D", 1, 7, "the character '\u201C'", "use straight quotes" },
        { "let a = don\u2019t", 1, 12, "the character '\u2019'", "use straight quotes" },
        { "let a = \u2018b\u2019", 1, 9, "the character '\u2018'", "use straight quotes" },
        { "let a\u200Bb = 1", 1, 6, "invisible character U+200B", "delete it" },
        { "f \u200B x", 1, 3, "invisible character U+200B", "delete it" },
        { "f x\u200D", 1, 4, "invisible character U+200D", "" },
        { "f\u200F x", 1, 2, "invisible character U+200F", "" },
        { "f\u2060 x", 1, 2, "invisible character U+2060", "" },
        { "f\n\uFEFFx", 2, 1, "invisible character U+FEFF", "" },
        { "f a\u202Eb", 1, 4, "invisible character U+202E", "" },
        { "f a\u061Cb", 1, 4, "invisible character U+061C", "direction" },
        { "f \"a\u061Cb\"", 1, 5, "invisible character U+061C", "direction" },
        { "let \u2066a = 1", 1, 5, "invisible character U+2066", "" },
        { "5\u200B", 1, 2, "invisible character U+200B", "" },
        // In strings and comments, those that change the direction.
        { "f \"a\u202Eb\"", 1, 5, "invisible character U+202E", "direction" },
        { "f 'a\u2069b'", 1, 5, "invisible character U+2069", "direction" },
        { "f $\"a\u202A{b}\"", 1, 6, "invisible character U+202A", "direction" },
        { "f // a\u2067b", 1, 7, "invisible character U+2067", "direction" },
        { "(* a\n \u2066 *) f", 2, 2, "invisible character U+2066", "direction" },
        { "f\n# \u202D", 2, 3, "invisible character U+202D", "direction" },
        // One for a line is enough.
        { "f \"\u202E \u2066 b\u2069\"", 1, 4, "invisible character U+202E", "direction" },
    })));
}

TEST_CASE("Typographic characters in strings and comments", "[frontend][parser]")
{
    auto const* const source = GENERATE("f \"\u201Ca\u201D \u2019 \u200B\"",
                                        "f 'a\u200Db' // \u201Ca\u201D \u200B",
                                        "\uFEFFf x",
                                        "f \u00E4\u00F6");
    CAPTURE(source);
    CHECK_THAT(parsed(source).diagnostics, IsEmpty());
}

TEST_CASE("A character that changes the direction is found behind other mistakes", "[frontend][parser]")
{
    auto const result = parsed("f (\n // \u202E\nlet x = 1\n(* \u2066 *)");
    REQUIRE(result.diagnostics.size() == 3);
    // The missing ')' is noticed after line 2 has been read.
    CHECK(result.diagnostics[0].range.line == 2);
    CHECK(result.diagnostics[1].range.line == 1);
    CHECK(result.diagnostics[2].range.line == 4);
}

TEST_CASE("Mistakes in patterns", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "match x with | [a, b] -> 1",
          1,
          18,
          "expected ']' to close the '[' at 1:16, but found ','",
          "separated by ';'" },
        { "match x with | [a; rest...] -> 1", 1, 24, "expected ']' to close", "first :: rest" },
        { "match x with | [a -> 1", 1, 19, "expected ']' to close the '[' at 1:16", "" },
        { "match x with | {} -> 1", 1, 17, "expected the name of a field, but found '}'", "" },
        { "match x with | { a, b } -> 1", 1, 19, "expected '}' to close", "separated by ';'" },
        { "match x with | { a: 1 } -> 1", 1, 19, "expected '}' to close", "name = pattern" },
        { "match x with | { 1 } -> 1", 1, 18, "expected the name of a field, but found '1'", "" },
        { "match x with | { if } -> 1", 1, 18, "expected the name of a field, but found 'if'", "" },
        { "match x with | a :: -> 1", 1, 21, "expected a name or pattern, but found '->'", "" },
        { "match x with | 1 | -> 1", 1, 20, "expected a name or pattern, but found '->'", "" },
        { "match x with | 1 as 2 -> 1", 1, 21, "expected a name after 'as', but found '2'", "" },
        { "match x with | 1 as _ -> 1",
          1,
          21,
          "expected a name after 'as', but found '_'",
          "leave out 'as _'" },
        { "match x with | (1 | 2 as _) -> 1", 1, 26, "expected a name after 'as'", "leave out 'as _'" },
        { "match x with | (a, b as _) -> 1", 1, 25, "expected a name after 'as'", "leave out 'as _'" },
        { "match x with | [a; b as _] -> 1", 1, 25, "expected a name after 'as'", "leave out 'as _'" },
        { "let (y as _) = 2", 1, 11, "expected a name after 'as'", "leave out 'as _'" },
        { "let f (y as _) = 2", 1, 13, "expected a name after 'as'", "leave out 'as _'" },
        { "fun (y as _) -> 2", 1, 11, "expected a name after 'as'", "leave out 'as _'" },
    })));
}

TEST_CASE("Mistakes in types", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "let x: list<i64 where self > 0> = 1",
          1,
          17,
          "a condition inside '<…>' needs parentheses",
          "(i64 where self > 0)" },
        { "let x: list<i64 -> i64> = 1", 1, 17, "a function type inside '<…>' needs parentheses", "" },
        { "let x: list<i64 = 1", 1, 17, "expected '>' to close the '<' at 1:12, but found '='", "" },
        { "let x: list<> = 1", 1, 13, "expected a type, but found '>'", "" },
        { "let x: = 1", 1, 8, "expected a type, but found '='", "" },
        { "let x: { a: i64 } = 1", 1, 8, "expected a type, but found '{'", "type Point" },
        { "let x: (i64, str = 1", 1, 18, "expected ')' to close the '(' at 1:8", "" },
        { "let x: (a: i64) = 1", 1, 8, "only the parameters of a function type can have names", "" },
        { "let x: i64 where = 1", 1, 18, "expected an expression after 'where'", "" },
        { "let x: str where self != 'abc' = 1",
          1,
          26,
          "a string in a type or clause cannot have single quotes",
          "write \"abc\"" },
        { "let x: str where self != 'Abc' = 1",
          1,
          26,
          "a string in a type or clause cannot have single quotes",
          "write \"Abc\"" },
        { "let x: i64 != 3", 1, 12, "expected '=' after the name in the 'let' at 1:1, but found '!='", "" },
        { "let f (g: a -> b uses) = 1",
          1,
          22,
          "expected an effect such as 'fs.read', or 'none', but found ')'",
          "" },
        { "let f (g: a -> b uses net, none) = 1", 1, 28, "'none' stands alone", "" },
        { "let f (g: a -> b uses none, net) = 1", 1, 23, "'none' stands alone", "" },
    })));
}

TEST_CASE("The parser goes on after an error", "[frontend][parser]")
{
    auto const* const broken = GENERATE("let f x = (x + 1",
                                        "let f x =",
                                        "let f x = x +",
                                        "let f x =\n    if x then\n    2",
                                        "let f x = [1; 2",
                                        "let f x = { a = 1",
                                        "let f x = $\"a{x",
                                        "let f x = $\"a{x \"",
                                        "let f x = \"a $(b",
                                        "let f x = $((1 + 2",
                                        "let f x = 'a",
                                        "let f x = \"a",
                                        "let f x = (\n    1 +\n)",
                                        "let f x =\n    match x with\n    | 1 = 2\n    | 3 -> 4",
                                        "let f x =\n    match x with\n    | 1 as _ -> 2\n    | 3 -> 4",
                                        "let f (x as _) = x");
    auto const source = std::string { broken } + "\nlet g y = y + 1\ng 2\n";
    auto const result = parsed(source);
    CAPTURE(source, shown(result, source), print(result.file));
    CHECK(result.diagnostics.size() == 1);
    // An ErrorStmt stands behind the broken statement: in the function, or else behind it.
    REQUIRE(result.file.statements.size() >= 3);
    // What could be read of the broken function is there, so its name is known.
    auto const& function = std::get<Let>(result.file.statements.front()->node).bindings.front();
    CHECK(std::get<NamePattern>(function.target->node).name == "f");
    CHECK_THAT(print(result.file), Catch::Matchers::EndsWith("(let g (y) (+ y 1))\n(call g 2)"));
}

TEST_CASE("The parser goes on after an error in a module", "[frontend][parser]")
{
    auto const* const broken =
        GENERATE("let f x = (x + 1",
                 "let f x =",
                 "let f x = x +",
                 "let f x =\n            if x then\n            2",
                 "let f x = [1; 2",
                 "let f x = { a = 1",
                 "let f x = $\"a{x \"",
                 "let f x = 'a",
                 "let f x = \"a",
                 "let f x = 1 )",
                 "let f x = 1\n          ensures x",
                 "let f x =\n            match x with\n            | 1 = 2\n            | 3 -> 4",
                 "type T = i64",
                 "let f x = 1\n      ensures x",
                 "let f x = 1\n      f x",
                 "print 1",
                 "import Math )",
                 "module C =\n            let = 1");
    // At the start, in the middle and at the end of the inner module.
    auto const [before, after] = GENERATE(values<std::pair<std::string_view, std::string_view>>({
        { "", "        let g = 1\n        let h = 2\n" },
        { "        let g = 1\n", "        (* a\n comment *)\n\n        let h = 2\n" },
        { "        let g = 1\n        let h = 2\n", "" },
    }));
    auto const source = std::format(
        "module A =\n    module B =\n{}        {}\n{}    let i = 3\nlet j = 4\n", before, broken, after);
    auto const result = parsed(source);
    CAPTURE(source, shown(result, source), print(result.file));
    CHECK(result.diagnostics.size() == 1);
    CHECK(isSound(result.file));
    CHECK(result.file.statements.size() == 2);
    auto const printed = print(result.file);
    CHECK_THAT(printed, Catch::Matchers::StartsWith("(module A (block (module B (block "));
    CHECK_THAT(printed, ContainsSubstring("(let g 1)"));
    CHECK_THAT(printed, ContainsSubstring("(let h 2)"));
    CHECK_THAT(printed, Catch::Matchers::EndsWith(")) (let i 3)))\n(let j 4)"));
}

TEST_CASE("Each mistake in a module is reported", "[frontend][parser]")
{
    auto const* const source = "module A =\n"
                               "    let a = )\n"
                               "    let b = 1\n"
                               "    print b\n"
                               "    module B =\n"
                               "        let c = 1 1 )\n"
                               "        let d = (\n"
                               "    let e = return 1\n"
                               "f )\n";
    auto const result = parsed(source);
    auto lines = std::vector<uint32_t> {};
    for (auto const& diagnostic: result.diagnostics)
        lines.push_back(diagnostic.range.line);
    CAPTURE(shown(result, source));
    CHECK(lines == std::vector<uint32_t> { 2, 4, 6, 7, 8, 9 });
}

TEST_CASE("Each mistake is reported once", "[frontend][parser]")
{
    auto const* const source = "let a = \"$x\" + \"$y\"\n"
                               "let b = (1\n"
                               "let c = return 1\n"
                               "let d = 1 1 )\n";
    auto const result = parsed(source);
    auto lines = std::vector<uint32_t> {};
    for (auto const& diagnostic: result.diagnostics)
        lines.push_back(diagnostic.range.line);
    CAPTURE(shown(result, source));
    CHECK(lines == std::vector<uint32_t> { 1, 1, 2, 3, 4 });
}

TEST_CASE("The parser goes on in a block after an error", "[frontend][parser]")
{
    // The broken statement stands in the column of the block.
    auto const* const broken = GENERATE("let a = (x + 1",
                                        "let a =",
                                        "let a = x +",
                                        "let a =\n        if x then\n        2",
                                        "let a = [1; 2",
                                        "let a = $\"a{x \"",
                                        "let a = \"a",
                                        "let a = f (\n        1,\n    2 3",
                                        "x.",
                                        "x )",
                                        "g x y )\n      z",
                                        "match x with\n    | 1 = 2\n    | 3 -> 4",
                                        "if x then (\n        1\n    else 2",
                                        "while x\n        g 1",
                                        "for i in do\n        g i");
    auto const* const behind = GENERATE("", "\n    # a comment\n", "\n\n");
    auto const source =
        std::format("let f x =\n    let before = 1\n    {}{}\n    let after = 2\n    after\nlet last = 3\n",
                    broken,
                    behind);
    auto const result = parsed(source);
    CAPTURE(source, shown(result, source), print(result.file));
    CHECK(result.diagnostics.size() == 1);
    CHECK(isSound(result.file));
    REQUIRE(result.file.statements.size() >= 2);
    CHECK_THAT(print(result.file), ContainsSubstring("(let before 1)"));
    CHECK_THAT(print(result.file), ContainsSubstring("(let after 2)"));
    CHECK_THAT(print(result.file), Catch::Matchers::EndsWith("(let last 3)"));
}

TEST_CASE("The parser goes on in the innermost block with another line", "[frontend][parser]")
{
    auto const* const source = "let f x =\n"
                               "    for i in x do\n"
                               "        g (i\n"
                               "        let inner = 1\n"
                               "        g inner )\n"
                               "    let outer = 2\n"
                               "    outer\n";
    auto const result = parsed(source);
    CAPTURE(shown(result, source), print(result.file));
    // The second mistake is in the same definition, so it can be a part of the first one.
    CHECK(result.diagnostics.size() == 1);
    auto const& function = std::get<Let>(result.file.statements.front()->node).bindings.front();
    auto const& body = std::get<Block>(function.body->node);
    // The loop, what was skipped behind it, and the two lines below.
    REQUIRE(body.statements.size() == 4);
    auto const& loop = std::get<For>(body.statements.front()->node);
    CHECK(std::get<Block>(loop.body->node).statements.size() >= 3);
}

TEST_CASE("A '=' that is meant to assign does not end the block", "[frontend][parser]")
{
    auto const* const source = "let f x =\n    let mut n = x\n    n = 5\n    let after = n\n    after\n";
    auto const result = parsed(source);
    CAPTURE(shown(result, source), print(result.file));
    CHECK(result.diagnostics.size() == 1);
    CHECK_THAT(print(result.file), ContainsSubstring("(let after n) after"));
}

TEST_CASE("The parser does not go on inside of a comment", "[frontend][parser]")
{
    auto const* const comment = GENERATE("    (* old\n    let b = 1 + \"s\"\n    *)\n",
                                         "      (* old (* inner\n    let b = 1\n *)\n    let b = 2\n    *)\n",
                                         "    (* one *) (* old\n    let b = 1\n    *)\n");
    auto const source = std::format("let f x =\n    let a = )\n{}    let after = 2\n    after\n", comment);
    auto const result = parsed(source);
    CAPTURE(source, shown(result, source), print(result.file));
    CHECK(result.diagnostics.size() == 1);
    CHECK_THAT(print(result.file), ContainsSubstring("(let after 2) after"));
    CHECK_THAT(print(result.file), !ContainsSubstring("(let b"));
}
