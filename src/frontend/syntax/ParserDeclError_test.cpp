// SPDX-License-Identifier: Apache-2.0
// What the parser says about declarations and clauses with mistakes.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/syntax/TestMistake.hpp>
#include <frontend/syntax/TestParser.hpp>
#include <frontend/syntax/TestPrograms.hpp>

using namespace endo::frontend::syntax;
using testing::Mistake;
using testing::parsed;
using testing::Programs;
using testing::Random;
using testing::shown;

namespace
{

/// Checks that there is one error, and what it says.
void checkMistake(Mistake const& mistake)
{
    CAPTURE(mistake.source, mistake.line, mistake.column, mistake.message, mistake.hint);
    CHECK_THAT(testing::differenceFrom(mistake), Catch::Matchers::IsEmpty());
}

/// Programs without strings and comments of several lines, into which clauses are put.
constexpr auto ClausePrograms = std::to_array<std::string_view>({
    R"(let f x
    requires x > 0
    ensures (if x > 1 then result > 0 else result == 0
        && result < 100)
  = xs |>
    map (fun y ->
        let z = y +
            1
        z)
    |> sum)",
    R"(module M =
    type T = { a: i64 where a > 0
               b: list<i64> }
    module N =
        let g (x: i64 where x > 0): i64 -> i64
            uses net
            requires p x &&
                q x
            decreases x
          = fun y ->
            let h z
                ensures result ==
                    z
              = z
            h (x,
               y)
    let c = [1;
             2])",
    R"(let outer a =
    let inner b
        requires a > b
      = match a with
        | 0 when b >
            1 -> { v = b
                   w = a }
        | _ -> { r with
            v = 1 }
    while a > 0 &&
        b do
        invariant a >= 0
        decreases a
        if a == b then
            a <- a - 1
        else
            a <- inner (a -
                2)
    for x in [for y in ys -> y] do
        assert x ?|
            true
    inner a)",
    R"(let X with
    get () = x
    and set (v) =
        x <- v
let rec even n
    decreases n
  = n == 0 || odd (n - 1)
and odd n
    decreases n
  = try even (n - 1) with
    | Error e -> lazy e
assume even 2 because "a"
if even 2 then
    seq { yield 1
          yield 2 }
else xs[0])",
    R"cmd(let deploy (host: str) ...args =
    let log = (& git log --format='%H %s' -n 5 | (lines))?
    & { TOKEN = env "T" ?| ""; N = 1 } ./deploy.sh ...args --to=$"{host}/x {f { a = "}" }}"
    match log with
    | [] -> & echo "none" ~/x *.txt file{1,2} [a-z]? > out.txt 2>&1
    | first :: _ ->
        & grep (first) a#b http://x/y  # comment
            -v é
            | head -n 1 | "sort" (* c *) -u
    | _ -> & 7z a x.7z ...(f args) &>> log
if (& test -f x) then
    & rm (x) -- -
else & true

[(& a b); (& c)] |> each (fun x -> & echo (x))
let t = & date
    | (trim)
)cmd",
});

/// Ends of lines behind which an expression, or something else, is missing.
constexpr auto LineEndings = std::to_array<std::string_view>({
    "|>",
    "&&",
    "||",
    "==",
    "!=",
    "<",
    "<=",
    ">",
    ">=",
    ">>",
    "<<",
    "::",
    "@",
    "..",
    "+",
    "-",
    "*",
    "/",
    "%",
    "**",
    "<-",
    "?|",
    ",",
    ";",
    "=",
    "->",
    ":",
    "(",
    "[",
    "{",
    "xs[",
    "$\"{",
    "f (a,",
    "{ a =",
    ".",
    "?.",
    "!",
    "|",
    "if",
    "if a then",
    "a then",
    "else",
    "match a with",
    "with",
    "try",
    "fun",
    "fun x ->",
    "lazy",
    "let y =",
    "let y = 1 in",
    "in",
    "do",
    "when",
    "where",
    "assert",
    "not",
    "and",
    "as",
    "because",
    "a b",
});

/// @param source A program into which a clause has been put, on a line of its own.
/// @param clause The clause: its word and the operand `qq`.
/// @return Whether the program has no mistake, although the clause is not in the tree. An operand can go on
///         in the next line.
[[nodiscard]] bool losesClause(std::string_view source, std::string_view clause)
{
    auto const result = parsed(source);
    if (!result.diagnostics.empty())
        return false;
    auto const text = print(result.file);
    auto const start = std::format("({} ", clause.substr(0, clause.find(' ')));
    auto position = text.find(start);
    while (position != std::string::npos)
    {
        auto operand = std::string_view { text }.substr(position + start.size());
        while (operand.starts_with('(') && operand.contains(' '))
            operand.remove_prefix(operand.find(' ') + 1);
        if (operand.starts_with("qq"))
            return false;
        position = text.find(start, position + 1);
    }
    return true;
}

} // namespace

TEST_CASE("Mistakes in type declarations", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "type Port = i64", 1, 13, "an alias needs a condition", "type Port = … where" },
        { "type Id = i64 | str", 1, 11, "each case of a union starts with a '|'", "| Red | Green" },
        { "type T = | a of i64", 1, 12, "the name of a case starts with a capital letter", "" },
        { "type T = | A of i64 where self > 0",
          1,
          21,
          "a condition in a case needs parentheses",
          "(i64 where self > 0)" },
        { "type T = | A of i64 -> i64", 1, 21, "a function type in a case needs parentheses", "" },
        { "type T = | A of x: i64 * str", 1, 26, "either all parts of a case have names, or none has", "" },
        { "type T = |", 1, 11, "expected the name of a case, but found the end of the file", "" },
        { "type T = { x: i64, y: i64 }", 1, 18, "expected '}' to close the '{' at 1:10", "separated by ';'" },
        { "type T = { x = 1 }", 1, 14, "expected ':' and a type after the name of a field", "" },
        { "type T = {}", 1, 11, "expected the name of a field", "" },
        { "type T<a> = | A", 1, 8, "expected a type parameter such as 'a, but found 'a'", "" },
        { "type T<'a = | A", 1, 11, "expected '>' to close the '<' at 1:7", "" },
        { "type = i64", 1, 6, "expected the name of the type, but found '='", "" },
        { "type T", 1, 7, "expected '=' after the name in the 'type' at 1:1", "" },
        { "type T =\nf", 1, 9, "expected a type, but found the end of the line", "" },
    })));
}

TEST_CASE("Mistakes in definitions and clauses", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "let global x = 1", 1, 5, "'let global' is not available in files", "'let export'" },
        { "let passthrough x = 1", 1, 5, "'let passthrough' is no longer needed", "remove" },
        { "let mut use x = 1", 1, 9, "'use' cannot follow the words before it", "" },
        { "let export private x = 1", 1, 12, "'private' cannot follow the words before it", "" },
        { "let export (a, b) = 1", 1, 12, "'export' needs a name, not a pattern", "one 'let' for each name" },
        { "let mut (a, b) = 1", 1, 9, "'mut' needs a name, not a pattern", "one 'let' for each name" },
        { "let mut a, b = 1", 1, 9, "'mut' needs a name, not a pattern", "one 'let' for each name" },
        { "let mut [a] = 1", 1, 9, "'mut' needs a name, not a pattern", "one 'let' for each name" },
        { "let rec { a = b } = 1", 1, 9, "'rec' needs a name, not a pattern", "one 'let' for each name" },
        { "let mut (a, b) as c = 1", 1, 9, "'mut' needs a name, not a pattern", "one 'let' for each name" },
        { "let mut a :: b = 1", 1, 9, "'mut' needs a name, not a pattern", "one 'let' for each name" },
        { "let export a as b = 1", 1, 12, "'export' needs a name, not a pattern", "" },
        { "let rec 1 = 1", 1, 9, "'rec' needs a name, not a pattern", "" },
        { "let f ...rest x = x", 1, 7, "it has to be the last one", "behind the others" },
        { "let f a ...(b: list<i64>) c ...d = a", 1, 9, "it has to be the last one", "" },
        { "let f = fun ...rest x -> x", 1, 13, "it has to be the last one", "" },
        { "let f x as = 1", 1, 9, "'as' is a reserved word", "choose another name" },
        { "let f x as y = 1", 1, 9, "'as' is a reserved word", "choose another name" },
        { "let rec f x = 1\nand (a, b) = 1",
          2,
          5,
          "'rec' needs a name, not a pattern",
          "one 'let' for each name" },
        { "let f (x: i64)\n    requires x > 0\n    uses net\n  = 1",
          3,
          5,
          "'uses' must come before 'requires'",
          "" },
        { "let f (x: i64): i64\n    decreases x\n    ensures x > 0\n  = 1",
          3,
          5,
          "'ensures' must come before 'decreases'",
          "" },
        { "let f x\n    uses net\n    uses env\n  = 1", 3, 5, "'uses' can only stand here once", "commas" },
        { "let f x\n    decreases x\n    decreases y\n  = 1",
          3,
          5,
          "'decreases' can only stand here once",
          "(a, b)" },
        { "let f x\n    requires\n  = 1", 3, 3, "expected an expression, but found '='", "" },
        { "let f x\n    uses\n    requires x\n  = 1", 2, 9, "expected an effect such as 'fs.read'", "" },
        { "let f x\n    requires x = 1\n  = 1",
          2,
          16,
          "this '=' ends the clauses, but there is another one below",
          "" },
        { "let f x\n    requires x\nf", 2, 15, "expected '=' after the name in the 'let' at 1:1", "" },
        { "while a do\n    decreases a\n    invariant b\n    c",
          3,
          5,
          "'invariant' must come before 'decreases'",
          "" },
        { "while a do\n    invariant b\nc",
          2,
          16,
          "expected a statement behind the clauses at the start of the 'while' at 1:1",
          "" },
        { "uses\nf x = 1", 2, 5, "expected the end of the statement, but found '='", "" },
    })));
}

TEST_CASE("A clause where none may stand is an error", "[frontend][parser]")
{
    constexpr auto InLoop = std::string_view { "'invariant' comes first in the body of the loop" };
    constexpr auto BeforeEqual = std::string_view { "'ensures' stands before '='" };
    constexpr auto BetweenHead = std::string_view { "'requires' stands between the head of a function" };
    constexpr auto StartsLine = std::string_view { "'ensures' starts a line of its own" };
    constexpr auto OwnLine = std::string_view { "'decreases' needs a line of its own" };
    checkMistake(GENERATE_COPY(values<Mistake>({
        // Behind the condition of a loop.
        { "while p x\n    invariant q\n  do\n    b", 2, 5, InLoop, "'do'" },
        { "while x > 0\n    invariant x > 0 do\n    b", 2, 5, InLoop, "" },
        { "while x > 0\n    invariant x > 0\n    b", 2, 5, InLoop, "" },
        { "while p x invariant q do\n    b", 1, 11, InLoop, "" },
        { "for x in f xs\n    invariant q do\n    b", 2, 5, InLoop, "" },
        { "while p x\n    requires q do\n    b", 2, 5, BetweenHead, "" },
        // In and behind the body of a loop.
        { "while a do invariant q\n    b", 1, 12, "'invariant' needs a line of its own", "" },
        { "while a do\n    invariant p x decreases y\n    b", 2, 19, OwnLine, "" },
        { "while a do\n    invariant x > 0 decreases y\n    b", 2, 21, OwnLine, "" },
        { "while a do\n    invariant p x requires y\n    b", 2, 19, BetweenHead, "" },
        { "while a do\n    invariant p\n  decreases x\n    b",
          3,
          3,
          "'decreases' starts in the column of the clause above it",
          "" },
        { "while a do b\n    invariant q", 2, 5, InLoop, "" },
        { "while a do\n    b\n      invariant q", 3, 7, "'invariant' stands at the start of the body", "" },
        // Behind the `=` of a definition.
        { "let f x = g x\n  ensures result > 0", 2, 3, BeforeEqual, "" },
        { "let f x = if x then a else b\n  ensures result > 0", 2, 3, BeforeEqual, "" },
        { "let f x = match x with | _ -> b\n  ensures result > 0", 2, 3, BeforeEqual, "" },
        { "let f x = fun y -> y\n  ensures result > 0", 2, 3, BeforeEqual, "" },
        { "let f x = a ?| b\n  ensures result > 0", 2, 3, BeforeEqual, "" },
        { "let f x = let y = 1 in y\n  ensures result > 0", 2, 3, BeforeEqual, "" },
        { "let f x = 1 +\n  ensures result > 0", 2, 3, "'ensures' stands between", "" },
        { "let f x =\n    g x\n  ensures result > 0", 3, 3, BeforeEqual, "" },
        { "let f x =\n    g x\n    ensures result > 0", 3, 5, "'ensures' stands between", "assert" },
        { "let f x =\n    g x\n      ensures result > 0", 3, 7, "'ensures' stands between", "assert" },
        { "let f x = g x\n  ensures -x > 0", 2, 3, BeforeEqual, "" },
        { "let f x = g x\n  ensures\n    x > 0", 2, 3, BeforeEqual, "" },
        { "let f x = g x\n  uses net", 2, 3, "'uses' stands before '='", "" },
        { "let f x = g x\nensures result > 0", 2, 1, "'ensures' stands between", "" },
        { "let X with get () = a\n  ensures p", 2, 3, BeforeEqual, "" },
        // In front of it, but not further right than the definition, or of the wrong kind.
        { "let f x\nrequires x\n  = 1", 2, 1, "'requires' is not further right than its 'let'", "" },
        { "let f x\n    invariant p x\n  = 1", 2, 5, "'invariant' stands at the start of the body", "" },
        { "let f x\n    requires p x invariant y\n  = 1",
          2,
          18,
          "'invariant' stands at the start of the body",
          "" },
        // Behind other statements and in their conditions.
        { "f x\n  requires y", 2, 3, BetweenHead, "assert" },
        { "f x\n  requires\n    y", 2, 3, BetweenHead, "" },
        { "if p a\n  requires b then c", 2, 3, BetweenHead, "" },
        { "if a then f x\n  requires b\nelse c", 2, 3, BetweenHead, "" },
        { "if a then b\nelse f x\n  requires b", 3, 3, BetweenHead, "" },
        { "match f x\n  requires b with | _ -> 1", 2, 3, BetweenHead, "" },
        { "match x with\n| A -> f x\n    requires b", 3, 5, BetweenHead, "" },
        { "match x with\n| A when p x\n    requires b -> 1", 3, 5, BetweenHead, "" },
        { "try f x\n  requires b\nwith | _ -> 1", 2, 3, BetweenHead, "" },
        { "fun x\n  requires b -> 1", 2, 3, BetweenHead, "" },
        { "x <- f y\n  requires b", 2, 3, BetweenHead, "" },
        { "assert p x\n  requires b", 2, 3, BetweenHead, "" },
        { "assume p x\n  requires b\n  because \"a\"", 2, 3, BetweenHead, "" },
        { "f x; requires y", 1, 6, BetweenHead, "" },
        { "open Math\n  requires b", 2, 3, BetweenHead, "" },
        { "uses net\n  requires b", 2, 3, BetweenHead, "" },
        { "f x\n  uses net", 2, 3, "'uses' line of a script stands before its first statement", "" },
        // In brackets.
        { "f (g x\n   requires b)", 2, 4, BetweenHead, "" },
        { "f (\n  requires b)", 2, 3, BetweenHead, "" },
        { "f (fun x -> g x\n   requires b)", 2, 4, BetweenHead, "" },
        { "[f a\n requires b]", 2, 2, BetweenHead, "" },
        { "xs[f a\n requires b]", 2, 2, BetweenHead, "" },
        { "{ a = f 1\n    requires b }", 2, 5, BetweenHead, "" },
        { "{ a = f 1\n  requires b }", 2, 3, BetweenHead, "" },
        { "{ f a\n  requires b }", 2, 3, BetweenHead, "" },
        { "$\"{f a\n requires b}\"", 2, 2, BetweenHead, "" },
        // In and behind types.
        { "let f (g: a -> b where p self uses net) = 1",
          1,
          31,
          "'uses' comes before 'where'",
          "uses net where" },
        { "let f (g: a -> b where p self\n  uses net) = 1", 2, 3, "'uses' comes before 'where'", "" },
        { "let f x: a -> b where p self uses net = 1", 1, 30, "'uses' comes before 'where'", "" },
        { "type T = a -> b where p self uses net", 1, 30, "'uses' comes before 'where'", "" },
        { "let f (x: i64 where p x requires y) = 1", 1, 25, BetweenHead, "" },
        { "let f (x: i64\n  requires y) = 1", 1, 14, "expected ')' to close the '(' at 1:7", "" },
        { "type T = i64 where p self\n  requires y", 2, 3, BetweenHead, "" },
        { "type T = { a: i64\n           requires y }", 2, 12, BetweenHead, "" },
        { "type T = { a: i64 where p a\n             requires y }", 2, 14, BetweenHead, "" },
        { "type T =\n    | A of i64\n    requires y", 3, 5, BetweenHead, "" },
        // In modules.
        { "module M =\n    let a = f 1\n      ensures b\n    let c = 1", 3, 7, BeforeEqual, "" },
        { "module M =\n    let a = f 1\n    ensures b\n    let c = 1", 3, 5, "'ensures' stands between", "" },
        { "module M\n    requires b\n  =\n    let c = 1", 2, 5, BetweenHead, "" },
        // Something else is missing in front of a clause that stands right.
        { "let f x\n    requires (x > 0\n    ensures y\n  = 1",
          2,
          20,
          "expected ')' to close the '(' at 2:14, but found the end of the line",
          "" },
        { "let f x\n    requires\n    ensures y\n  = 1",
          2,
          13,
          "expected an expression after 'requires'",
          "" },
        { "let f x\n    requires x >\n    ensures y\n  = 1", 2, 17, "expected an expression after '>'", "" },
        { "while a do\n    invariant x >\n    decreases y\n    b",
          2,
          18,
          "expected an expression after '>'",
          "" },
        { "let f x:\n    requires y\n  = 1", 1, 9, "expected a type, but found the end of the line", "" },
        { "let f x\n    requires xs |>\n    ensures p\n  = 1",
          2,
          19,
          "expected an expression after '|>'",
          "" },
        { "while a do\n    invariant xs |>\n    decreases x\n    b",
          2,
          20,
          "expected an expression after '|>'",
          "" },
        { "let f x = xs |>\n  ensures x", 2, 3, "'ensures' stands between", "" },
        // Behind an operator in a condition.
        { "let f x\n    requires x > 0 && ensures y\n  = 1", 2, 23, StartsLine, "finish the condition" },
        { "let f x\n    requires x > 0 && !ensures y\n  = 1", 2, 24, StartsLine, "" },
        { "let f x\n    requires xs |> ensures y\n  = 1", 2, 20, StartsLine, "" },
        { "let f x\n    requires ensures y\n  = 1", 2, 14, StartsLine, "" },
        { "while p && invariant q do\n    b", 1, 12, "'invariant' starts a line of its own", "" },
        { "for x in xs @ invariant q do\n    b", 1, 15, "'invariant' starts a line of its own", "" },
        { "while a do\n    invariant p && decreases y\n    b", 2, 20, "'decreases' starts a line", "" },
        { "type T = i64 where a && ensures b", 1, 25, StartsLine, "" },
        { "let f (x: i64 where a || ensures b) = 1", 1, 26, StartsLine, "" },
        // Two conditions.
        { "type T = i64 where a > 0 where b",
          1,
          26,
          "there is already a condition",
          "join conditions with '&&'" },
        { "type T = i64\n  where a\n  where b", 3, 3, "there is already a condition", "'&&'" },
        { "let f (x: i64 where p x where -x < 1) = 1", 1, 25, "there is already a condition", "'&&'" },
        { "let f x: i64 where p x where b = 1", 1, 24, "there is already a condition", "'&&'" },
        { "type T = { a: i64 } where p a where b", 1, 31, "there is already a condition", "'&&'" },
    })));
}

TEST_CASE("A clause on a line of its own never gets lost", "[frontend][parser]")
{
    // Wherever the line is put into a program, it is read as a clause, or it is an error.
    auto const word = GENERATE(std::string_view { "uses" }, "requires", "ensures", "invariant", "decreases");
    auto const column = GENERATE(std::size_t { 0 }, 2, 4, 8, 12, 16);
    auto const operand = GENERATE(std::string_view { " qq" }, " -qq", "\n                  qq");
    auto const clause = std::format("{}{}{}\n", std::string(column, ' '), word, operand);
    auto const printed = std::format("({} {}", word, operand.contains('-') ? "(- qq)" : "qq");
    for (auto const program: Programs)
    {
        auto lineStart = std::size_t { 0 };
        while (lineStart < program.size())
        {
            auto source = std::string { program };
            source.insert(lineStart, clause);
            auto const result = parsed(source);
            auto const text = print(result.file);
            // In a comment, it is just text.
            if (result.diagnostics.empty() && text.contains(word) && !text.contains(printed))
            {
                CAPTURE(source, text);
                FAIL_CHECK("the clause got lost");
            }
            lineStart = program.find('\n', lineStart) + 1;
        }
    }
    SUCCEED();
}

TEST_CASE("A clause below an open expression never gets lost", "[frontend][parser]")
{
    // Something is missing at the end of the line above, and the clause must not take its place.
    auto const ending = GENERATE(from_range(LineEndings));
    auto const& [before, clause, after] = GENERATE(values<std::array<std::string_view, 3>>({
        { "let f x\n    requires xs", "\n    ensures qq", "\n  = 1" },
        { "let f x\n    requires (xs", "\n    ensures qq", ")\n  = 1" },
        { "while a do\n    invariant xs", "\n    decreases qq", "\n    b" },
        { "while xs", "\n    invariant qq", "\n  do\n    b" },
        { "let f x = xs", "\n    ensures qq", "" },
        { "let f x =\n    xs", "\n    ensures qq", "\n    y" },
        { "type T = i64 where xs", "\n    requires qq", "" },
    }));
    auto const source = std::format("{} {}{}{}", before, ending, clause, after);
    CAPTURE(source);
    CHECK(!losesClause(source, clause.substr(clause.find_first_not_of("\n "))));
}

TEST_CASE("A clause put into a changed program never gets lost", "[frontend][parser]")
{
    constexpr auto Rounds = 3000;
    constexpr auto Words =
        std::to_array<std::string_view>({ "uses", "requires", "ensures", "invariant", "decreases" });
    auto random = Random { .state = 20'261'223 };
    auto const below = [&](std::size_t bound) {
        return random.next() % bound;
    };

    for ([[maybe_unused]] auto const round: std::views::iota(0, Rounds))
    {
        auto lines = std::vector<std::string> {};
        for (auto const line: std::views::split(ClausePrograms[below(ClausePrograms.size())], '\n'))
            lines.emplace_back(line.begin(), line.end());
        // Lines end with an operator or open bracket, or change their indentation.
        for ([[maybe_unused]] auto const change: std::views::iota(std::size_t { 0 }, below(3)))
        {
            auto& line = lines[below(lines.size())];
            if (below(3) == 0)
                line.insert(0, below(6), ' ');
            else
                line.append(" ").append(LineEndings[below(LineEndings.size())]);
        }
        auto const word = Words[below(Words.size())];
        auto const position = below(lines.size() + 1);
        auto const clause = std::format("{} qq", word);
        // Half of the clauses stand in the column of the line below.
        auto const isAligned = position < lines.size() && below(2) == 0;
        auto const column =
            isAligned ? std::min(lines[position].find_first_not_of(' '), lines[position].size()) : below(17);
        lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(position),
                     std::string(column, ' ') + clause);

        auto source = std::string {};
        for (auto const& line: lines)
            source.append(line).append("\n");
        if (losesClause(source, clause))
        {
            CAPTURE(source);
            FAIL_CHECK("the clause got lost");
        }
    }
    SUCCEED();
}

TEST_CASE("Mistakes in modules, properties and other declarations", "[frontend][parser]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "export X", 1, 1, "'export' is not available in files", "let export" },
        { "let export f x = x", 1, 12, "functions cannot be exported to the environment", "" },
        { "let export rec f = x", 1, 16, "functions cannot be exported to the environment", "" },
        { "f x\nuses net\ng", 2, 1, "the 'uses' line of a script stands before its first statement", "" },
        { "f x\nrequires proof", 2, 1, "'requires proof' stands before the first statement", "" },
        { "requires proof\nuses net\nf", 2, 1, "'uses' line of a script stands before", "" },
        { "without proof x\nf", 1, 15, "expected the end of the statement", "" },
        { "let f x: own T = x",
          1,
          10,
          "'own' stands only in front of the type of a parameter",
          "leave it out" },
        { "let f (g: T -> mut T) = g", 1, 16, "'mut' stands only in front of the type of a parameter", "" },
        { "let f (x: list<own T>) = x", 1, 16, "'own' stands only in front of the type of a parameter", "" },
        { "f (mut 5)", 1, 8, "only a name can be lent with 'mut'", "let mut x" },
        { "f (mut a, b)", 1, 9, "expected ')'", "" },
        { "type C = { n: i64 } closed by 5",
          1,
          31,
          "expected the name of a function behind 'closed by'",
          "" },
        { "requires proof x\nf", 1, 16, "expected the end of the statement", "" },
        { "requires proof > 0\nf", 1, 16, "expected the end of the statement", "" },
        { "requires x > 0\nf", 1, 1, "'requires' stands between", "" },
        { " uses net\n g", 1, 2, "the 'uses' line of a script stands before its first statement", "" },
        { "let f x =\n    requires x > 0\n    x", 2, 5, "'requires' stands between", "assert" },
        { "while a do\n    b\n    invariant c", 3, 5, "'invariant' stands at the start of the body", "" },
        { "module Math =\n    let a = 1\n    print a\nf", 3, 5, "a module contains only definitions", "" },
        { "module Math = 1", 1, 15, "a module contains only definitions", "" },
        { "module Math\nf", 1, 12, "expected '=' after the name in the 'module' at 1:1", "" },
        { "module Math =\nf", 1, 14, "expected a body after the '=' of the 'module' at 1:1", "" },
        { "open Math with a", 1, 16, "expected names in parentheses", "open Math with (square, cube)" },
        { "open Math with ()", 1, 17, "expected a name, but found ')'", "" },
        { "open Math with (a", 1, 18, "expected ')' to close the '(' at 1:16", "" },
        { "let X with 1", 1, 12, "expected 'get' or 'set' in the property of the 'let' at 1:1", "" },
        { "let X with get x = 1", 1, 12, "'get' has one parameter", "get ()" },
        { "let X with set = 1", 1, 12, "'set' has one parameter", "set (v)" },
        { "let X with get () = 1 and get () = 2", 1, 27, "the property already has a 'get'", "" },
        { "let mut X with get () = 1", 1, 9, "a property cannot be 'mut'", "" },
        { "assume x > 0", 1, 13, "expected 'because' after the condition of the 'assume' at 1:1", "reason" },
        { "assume x because y", 1, 18, "expected a reason in quotes after 'because'", "" },
        { "open-json \"f\" as { name: str }", 1, 15, "is not available", "" },
        { "let r = open-json \"f\" as Row", 1, 23, "is not available", "" },
        { "f x |> g as Row |> h", 1, 10, "is not available", "" },
        { "x | from-json as Row", 1, 3, "only available at the prompt", "'|>'" },
        { "f (open-csv \"f\" as Row)", 1, 17, "is not available", "" },
        { "import M as N", 1, 10, "'as' is not available in 'import'", "open M with (…)" },
        { "import A.B as N", 1, 12, "'as' is not available in 'import'", "the full name" },
        { "open M as N", 1, 8, "'as' is not available in 'open'", "open M with (…)" },
        { "assert x = 1", 1, 10, "expected the end of the statement, but found '='", "" },
    })));
}
