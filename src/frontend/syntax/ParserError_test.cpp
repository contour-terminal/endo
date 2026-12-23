// SPDX-License-Identifier: Apache-2.0
// What the parser says about sources with mistakes, and that none of them can harm it.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/syntax/TestParser.hpp>

using namespace endo::frontend::syntax;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::IsEmpty;
using testing::isSound;
using testing::parsed;
using testing::shown;

namespace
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
void checkMistake(Mistake const& mistake)
{
    auto const result = parsed(mistake.source);
    CAPTURE(mistake.source, shown(result, mistake.source));
    REQUIRE(result.diagnostics.size() == 1);
    auto const& error = result.diagnostics.front();
    CHECK_THAT(error.message, ContainsSubstring(std::string { mistake.message }));
    CHECK(error.range.line == mistake.line);
    CHECK(error.range.column == mistake.column);
    CHECK_THAT(error.hint, ContainsSubstring(std::string { mistake.hint }));
}

/// A text repeated.
[[nodiscard]] std::string repeated(std::string_view text, std::size_t count)
{
    auto result = std::string {};
    result.reserve(text.size() * count);
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, count))
        result += text;
    return result;
}

/// Checks what holds for every source: it is read without a crash, errors have places in the file,
/// no two are at the same place, and the tree is sound.
/// @return The number of errors.
std::size_t checkRobust(std::string const& source)
{
    auto const result = parsed(source);
    auto const text = print(result.file);
    auto places = std::vector<std::pair<uint32_t, uint32_t>> {};
    for (auto const& diagnostic: result.diagnostics)
        places.emplace_back(diagnostic.range.line, diagnostic.range.column);
    auto const hasPlaces =
        std::ranges::all_of(places, [](auto const& place) { return place.first > 0 && place.second > 0; });
    std::ranges::sort(places);
    if (!hasPlaces || std::ranges::adjacent_find(places) != places.end() || !isSound(result.file))
    {
        CAPTURE(source, shown(result, source), text);
        FAIL_CHECK("an error without a place, two at the same place, or a tree that is not sound");
    }
    return places.size();
}

/// Numbers that look random and are the same on every platform and in every run.
struct Random
{
    uint64_t state; ///< The last number; not 0.

    /// @return The next number.
    [[nodiscard]] uint64_t next() noexcept
    {
        constexpr auto Factor = uint64_t { 48'271 };
        constexpr auto Modulus = uint64_t { 2'147'483'647 };
        state = state * Factor % Modulus;
        return state;
    }
};

/// Sources that contain every construct, without mistakes.
constexpr auto Programs = std::to_array<std::string_view>({
    R"(let rec fact (n: i64): i64 =
    if n <= 1 then 1
    elif n == 2 then 2
    else n * fact (n - 1)
and other x = x[0].a?.b ?| -1

print (fact 5)
)",
    R"(let classify n =
    match n, true with
    | 0, _ -> "zero"
    | Some (x, 'y'), false when x > 1 && !y ->
        let mut z = x
        z <- z ** 2
        $"a{z + 1}b{{c}}{f "x"}"
    | _ -> (* a
 comment *) 'other'
)",
    R"(for (a, b) in [for x in 1..2..9 when p x -> (x, x)] do
    while a < b do
        if a == 5MB then break else continue
        r.value <- xs |> filter (_ != 0) |> map _.name
)",
    R"(let r = { base with
    a = fun x y -> { let q = x; q :: ys @ zs }
    b = 1.5h }
try seq { yield 1; yield! rest } with
| Error e -> lazy e
try f >> g << h finally close ()
let s = let t = 5 in t % 2
)",
});

} // namespace

TEST_CASE("Mistakes with a message of their own", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "let x = 1\nprint \"Hello, $name\"", 2, 15, "use $\"Hello, {name}\"", "\\$" },
        { "f \"${a} {b} \\\"c\\\"\"", 1, 4, "use $\"{a} {{b}} \\\"c\\\"\"", "" },
        { "f \"a $(date)\"\ng", 1, 6, "'$(…)' is not available in files", "(& command)?" },
        { "f $HOME", 1, 3, "'$HOME' is not available in files", "env \"HOME\"" },
        { "f $1", 1, 3, "'$1' is not available in files", "'args'" },
        { "f `date`", 1, 3, "backticks are not available in files", "(& command)?" },
        { "return 1", 1, 1, "'return' is not available in files", "the last expression" },
        { "let f x =\n    return 1\nf 1", 2, 5, "'return' is not available in files", "" },
        { "let f x =\n\tlet y = x\n\ty\nf 1", 2, 1, "use spaces for indentation", "" },
        { "let x=5", 1, 5, "'x=5' is read as one word", "put spaces around the '='" },
        { "f xs@ys", 1, 3, "'xs@ys' is read as one word", "put spaces around the '@'" },
        { "f 5kg", 1, 4, "'kg' is not a unit", "KB" },
        { "f 0x", 1, 3, "the number '0x' is not complete", "" },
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
        { "let mut use x = 1", 1, 9, "'use' cannot follow", "" },
        { "xs.[0]", 1, 4, "expected the name of a field, but found '['", "xs[i]" },
        { "x ^ 2", 1, 3, "but found '^'", "'**'" },
    })));
}

TEST_CASE("Something is missing", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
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
          2,
          1,
          "expected 'with' after the value of the 'match' at 1:1, but found '|'",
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
        { "while a\n    b\nc", 2, 6, "expected 'do' after the condition of the 'while' at 1:1", "" },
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

TEST_CASE("What later stages of the parser read is reported as not supported", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "type X = i64\nf", 1, 1, "declarations with 'type' are not supported yet", "" },
        { "type Box<'a> =\n    | Box of 'a\nf", 1, 1, "declarations with 'type' are not supported yet", "" },
        { "import Foo\nf", 1, 1, "declarations with 'import' are not supported yet", "" },
        { "let f x: list<i64> = x", 1, 14, "types with '<' are not supported yet", "" },
        { "let f (x: 'a) = x\nf", 1, 11, "types with ''a' are not supported yet", "" },
        { "let f x\n    requires x > 0\n  =\n    x\nf",
          2,
          5,
          "clauses such as 'requires' are not supported yet",
          "" },
        { "let export mut x = 1", 1, 5, "definitions with 'export' are not supported yet", "" },
        { "let global x = 1", 1, 5, "definitions with 'global' are not supported yet", "" },
        { "match x with | a :: b -> 1", 1, 18, "patterns with '::' are not supported yet", "" },
        { "match x with | [] -> 1", 1, 16, "patterns with '[' are not supported yet", "" },
        { "let { x; y } = p", 1, 5, "patterns with '{' are not supported yet", "" },
        { "& echo it's\nf", 1, 1, "commands are not supported yet", "" },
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
                                        "let f x =\n    match x with\n    | 1 = 2\n    | 3 -> 4");
    auto const source = std::string { broken } + "\nlet g y = y + 1\ng 2\n";
    auto const result = parsed(source);
    CAPTURE(source, shown(result, source), print(result.file));
    CHECK(result.diagnostics.size() == 1);
    REQUIRE(result.file.statements.size() == 3);
    // What could be read of the broken function is there, so its name is known.
    auto const& function = std::get<Let>(result.file.statements.front()->node).bindings.front();
    CHECK(std::get<NamePattern>(function.target->node).name == "f");
    CHECK_THAT(print(result.file), Catch::Matchers::EndsWith("(let g (y) (+ y 1))\n(call g 2)"));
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

TEST_CASE("Nesting has a limit", "[frontend][parser]")
{
    constexpr auto Many = std::size_t { 10'000 };
    auto const source = GENERATE_COPY(repeated("(", Many),
                                      "1" + repeated(" + 1", Many),
                                      "1" + repeated(" :: 1", Many),
                                      "x" + repeated("?", Many),
                                      "x" + repeated(".a", Many),
                                      "x" + repeated("[0]", Many),
                                      repeated("!", Many) + "x",
                                      repeated("- ", Many) + "x",
                                      repeated("[", Many),
                                      repeated("{ ", Many),
                                      repeated("fun x -> ", Many) + "x",
                                      repeated("lazy ", Many) + "x",
                                      repeated("f ?| ", Many) + "x",
                                      repeated("let x = ", Many) + "x",
                                      repeated("let x = 1 in ", Many) + "x",
                                      repeated("while a do ", Many) + "x",
                                      repeated("if a then ", Many) + "x",
                                      "if a then b" + repeated(" elif a then b", Many) + " else c",
                                      "$\"" + repeated("{x}", Many) + "\"",
                                      "let " + repeated("(", Many),
                                      "let " + repeated("Some ", Many) + "x = 1",
                                      "match x with | " + repeated("Some ", Many) + "x -> 1",
                                      "[" + repeated("for x in y -> ", Many) + "x]");
    auto const result = parsed(source + "\nlet ok = 1");
    CAPTURE(source.substr(0, 40));
    REQUIRE(result.diagnostics.size() == 1);
    CHECK_THAT(result.diagnostics.front().message,
               ContainsSubstring("nested too deeply, split this expression"));
    REQUIRE(result.file.statements.size() == 2);
    CHECK(isSound(result.file));
}

TEST_CASE("Nesting below the limit is accepted", "[frontend][parser]")
{
    constexpr auto Levels = std::size_t { 250 };
    auto const source = GENERATE_COPY(repeated("(", Levels) + "x" + repeated(")", Levels),
                                      "1" + repeated(" + 1", Levels),
                                      repeated("if a then ", Levels) + "x",
                                      "if a then b" + repeated(" elif a then b", Levels) + " else c",
                                      repeated("fun x -> ", Levels) + "x");
    auto const result = parsed(source);
    CAPTURE(source);
    CHECK_THAT(shown(result, source), IsEmpty());
    CHECK(isSound(result.file));
}

TEST_CASE("What is flat has no limit", "[frontend][parser]")
{
    constexpr auto Many = std::size_t { 10'000 };
    auto const source = GENERATE_COPY("[" + repeated("1; ", Many) + "]",
                                      "let f x =\n" + repeated("    g x\n", Many),
                                      repeated("x\n", Many),
                                      "f" + repeated(" x", Many),
                                      "{ " + repeated("a = 1; ", Many) + "}",
                                      "match x with" + repeated("\n| 1 -> 2", Many));
    CHECK_THAT(parsed(source).diagnostics, IsEmpty());
}

TEST_CASE("The sample programs have no mistakes", "[frontend][parser]")
{
    for (auto const program: Programs)
    {
        CAPTURE(program);
        CHECK_THAT(shown(parsed(program), program), IsEmpty());
    }
}

TEST_CASE("A program can end anywhere", "[frontend][parser]")
{
    for (auto const program: Programs)
        for (auto const length: std::views::iota(std::size_t { 0 }, program.size()))
            // A program that ends early has one mistake, at its end, or none.
            if (auto const source = std::string { program.substr(0, length) }; checkRobust(source) > 1)
            {
                CAPTURE(source, shown(parsed(source), source));
                FAIL_CHECK("more than one error");
            }
}

TEST_CASE("Changed programs do no harm", "[frontend][parser]")
{
    constexpr auto Rounds = 3000;
    constexpr auto MostChanges = 4;
    constexpr auto Pieces = std::to_array<std::string_view>({
        "(",  ")",  "[",  "]",  "{", "}",    "\"", "'",    "$\"", "`",    "$(", "$((", "(*", "*)", "\n",
        "\t", "\\", "|",  "->", "=", "let ", ";",  " in ", "&",   "\r",   "#",  "..",  "?|", "-1", "\xFF",
        "~",  "$x", "<(", "\0", ",", "0x",   "@",  "::",   "\n)", " if ", "//", "<<-", "_",  ">(", "\n| ",
    });
    auto random = Random { .state = 20'261'223 };
    auto const below = [&](std::size_t bound) {
        return random.next() % bound;
    };

    for ([[maybe_unused]] auto const round: std::views::iota(0, Rounds))
    {
        auto source = std::string { Programs[below(Programs.size())] };
        for ([[maybe_unused]] auto const change: std::views::iota(std::size_t { 0 }, 1 + below(MostChanges)))
        {
            auto const position = below(source.size() + 1);
            auto const piece = Pieces[below(Pieces.size())];
            auto const length = std::min(below(12), source.size() - position);
            switch (below(4))
            {
                case 0: source.insert(position, piece); break;
                case 1: source.erase(position, length); break;
                case 2: source.replace(position, length, piece); break;
                default: source.insert(position, source.substr(below(source.size() + 1), 40)); break;
            }
        }
        checkRobust(source);
    }
}

TEST_CASE("Random bytes do no harm", "[frontend][parser]")
{
    constexpr auto Rounds = 300;
    constexpr auto Length = 200;
    auto random = Random { .state = 42 };
    for ([[maybe_unused]] auto const round: std::views::iota(0, Rounds))
    {
        auto source = std::string {};
        for ([[maybe_unused]] auto const index: std::views::iota(0, Length))
            source += static_cast<char>((random.next() >> 8) & 0xFF);
        checkRobust(source);
    }
}

TEST_CASE("The time to read a file grows with its size only", "[frontend][parser]")
{
    // Each of these makes a parser slow that looks at the rest of the file for every mistake.
    constexpr auto Many = std::size_t { 20'000 };
    auto const line = GENERATE(as<std::string_view> {},
                               "\"$(\n",
                               "$\"{\n",
                               "$\"{\"\n",
                               "'\n",
                               "f (\n",
                               "(* a\n",
                               "f )\n",
                               "x `\n",
                               "let f = (\n",
                               "aaaaaaaaaa ");
    checkRobust(repeated(line, Many));
}
