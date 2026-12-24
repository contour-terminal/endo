// SPDX-License-Identifier: Apache-2.0
// Expressions and statements on one line, ranges and node numbers.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>

#include <cstdint>
#include <format>
#include <ranges>
#include <string>
#include <string_view>

#include <frontend/syntax/Printer.hpp>
#include <frontend/syntax/TestParser.hpp>

using namespace endo::frontend::syntax;
using endo::frontend::SourceRange;
using testing::isSound;
using testing::outcome;
using testing::parsed;
using testing::Sample;

namespace
{

/// Checks that a source has no errors and prints as expected.
void checkSample(Sample const& sample)
{
    CAPTURE(sample.source);
    CHECK(outcome(sample.source) == sample.printed);
}

/// The only statement of a source, which must have no errors.
template <typename Node>
[[nodiscard]] Node const& only(File const& file)
{
    REQUIRE(file.statements.size() == 1);
    auto const* const node = std::get_if<Node>(&file.statements.front()->node);
    REQUIRE(node != nullptr);
    return *node;
}

/// The place of the expression that is the only statement of a source.
[[nodiscard]] SourceRange rangeOf(std::string_view source)
{
    auto const result = parsed(source);
    CAPTURE(source);
    REQUIRE_THAT(result.diagnostics, Catch::Matchers::IsEmpty());
    return only<ExprStmt>(result.file).expr->range;
}

[[nodiscard]] SourceRange range(uint32_t line, uint32_t column, uint32_t endLine, uint32_t endColumn)
{
    return { .line = line, .column = column, .endLine = endLine, .endColumn = endColumn };
}

} // namespace

TEST_CASE("Operators bind as specified", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { "a + b * c", "(+ a (* b c))" },
        { "(a + b) * c", "(* (+ a b) c)" },
        { "a - b - c", "(- (- a b) c)" },
        { "2 ** 3 ** 2", "(** 2 (** 3 2))" },
        { "a * b ** c", "(* a (** b c))" },
        { "a % b / c", "(/ (% a b) c)" },
        { "(-x) ** 2", "(** (- x) 2)" },
        { "-(x ** 2)", "(- (** x 2))" },
        { "a - 2 ** 2", "(- a (** 2 2))" },
        { "a-2 ** 2", "(- a (** 2 2))" },
        { "2 ** -x", "(** 2 (- x))" },
        { "!a && b", "(&& (! a) b)" },
        { "!!a", "(! (! a))" },
        { "- 5", "(- 5)" },
        { "1 :: 2 :: xs @ ys", "(:: 1 (:: 2 (@ xs ys)))" },
        { "xs @ ys @ zs", "(@ (@ xs ys) zs)" },
        { "[1] @ [2] == xs", "(== (@ (list 1) (list 2)) xs)" },
        { "x == y :: rest", "(== x (:: y rest))" },
        { "xs @ ys != zs && b", "(&& (!= (@ xs ys) zs) b)" },
        { "x :: xs < ys", "(< (:: x xs) ys)" },
        { "a + 1 :: xs @ 1..n", "(:: (+ a 1) (@ xs (range 1 n)))" },
        { "a == b && c <> d", "(&& (== a b) (!= c d))" },
        { "a || b && c || d", "(|| (|| a (&& b c)) d)" },
        { "a < b + 1", "(< a (+ b 1))" },
        { "a <= b", "(<= a b)" },
        { "a >= b", "(>= a b)" },
        { "x <(y + 1)", "(< x (+ y 1))" },
        { "x >(y)", "(> x y)" },
        { "f >> g", "(>> f g)" },
        { "f << g >> h", "(>> (<< f g) h)" },
        { "xs |> f >> g", "(|> xs (>> f g))" },
        { "xs |> filter (_ != 0) |> map f", "(|> (|> xs (call filter (lambda _ (!= _ 0)))) (call map f))" },
        { "r.value <- r.value + 1", "(<- (. r value) (+ (. r value) 1))" },
        { "x <- xs |> f", "(<- x (|> xs f))" },
        { "1..5", "(range 1 5)" },
        { "[1..5]", "(list (range 1 5))" },
        { "[10..-1..n-1]", "(list (range 10 -1 (- n 1)))" },
    })));
}

TEST_CASE("Words that are names where the grammar does not look for them", "[frontend][parser]")
{
    auto const* const source =
        GENERATE("let not = 1", "let module = 1", "let import = 1", "let open = 1", "let get = 1");
    CAPTURE(source);
    CHECK(parsed(source).diagnostics.empty());
}

TEST_CASE("A minus is a sign or a subtraction", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { "n-1", "(- n 1)" },
        { "n - 1", "(- n 1)" },
        { "f -1", "(call f -1)" },
        { "f x -1", "(call f x -1)" },
        { "f x-1", "(- (call f x) 1)" },
        { "let r = a -x", "(let r (- a x))" },
        { "f a\n- x\n-1", "(call f a)\n(- x)\n-1" },
        { "(a)-1", "(- a 1)" },
        { "xs[0]-1.5", "(- (index xs 0) 1.5)" },
        { "n-5MB", "(- n (size 5 MB))" },
        { "3-1-1", "(- (- 3 1) 1)" },
        { "[1; -1]", "(list 1 -1)" },
        { "-1", "-1" },
        // The lexer takes a hyphen before a letter as part of the name.
        { "n-a", "n-a" },
        { "open-json x", "(call open-json x)" },
        // Behind a word that can start a statement, a minus that touches what follows is a sign.
        { "assert -x > 0", "(assert (> (- x) 0))" },
        { "assert -(x) > 0", "(assert (> (- x) 0))" },
        { "assert -1 < x", "(assert (< -1 x))" },
        { "assume -x > 0 because \"a\"", "(assume (> (- x) 0) \"a\")" },
        { "assert - x", "(- assert x)" },
        { "assert-1", "(- assert 1)" },
        { "assert -\n  x", "(- assert x)" },
    })));
}

TEST_CASE("Application, fields and elements", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { "f x y + 1", "(+ (call f x y) 1)" },
        { "f (g x) y", "(call f (call g x) y)" },
        { "f ()", "(call f ())" },
        { "xs[i]", "(index xs i)" },
        { "f [i]", "(call f (list i))" },
        { "f xs[i + 1] y", "(call f (index xs (+ i 1)) y)" },
        { "xs[0][1].name", "(. (index (index xs 0) 1) name)" },
        { "(g x)?.name ?| \"a\"", "(?| (?. (call g x) name) \"a\")" },
        { "find p xs ?| -1", "(?| (call find p xs) -1)" },
        { "a ?| b ?| c", "(?| a (?| b c))" },
        { "1 + a ?| b + c", "(+ 1 (?| a (+ b c)))" },
        { "f x?", "(call f (? x))" },
        { "(f x)?", "(? (call f x))" },
        { "x.type", "(. x type)" },
        { "x.if.Some", "(. (. x if) Some)" },
        { "t.0", "(. t 0)" },
        { "t.0.1", "(. (. t 0) 1)" },
        { "Size.fromKB 5", "(call (. Size fromKB) 5)" },
        { "Some x", "(call Some x)" },
        { "None", "None" },
        { "ref []", "(call ref (list))" },
        { "f ref 0", "(call f (call ref 0))" },
        { "f (ref 0) 1", "(call f (call ref 0) 1)" },
        { "f ref 0 ref x.y 2", "(call f (call ref 0) (call ref (. x y)) 2)" },
        { "ref ref 0", "(call ref (call ref 0))" },
        { "map ref xs", "(call map (call ref xs))" },
        { "xs |> map (ref)", "(|> xs (call map ref))" },
        { "r.ref 1", "(call (. r ref) 1)" },
        { "lazy f x", "(lazy (call f x))" },
        { "each fun x -> x + 1", "(call each (lambda x (+ x 1)))" },
    })));
}

TEST_CASE("Literals", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { "42", "42" },
        { "0xFF", "0xFF" },
        { "2.5e10", "2.5e10" },
        { "5MB", "(size 5 MB)" },
        { "0B", "(size 0 B)" },
        { "1.5h", "(time 1.5 h)" },
        { "f 5ms", "(call f (time 5 ms))" },
        { "true", "true" },
        { "()", "()" },
        { "'hello world'", "\"hello world\"" },
        { "'String'", "\"String\"" },
        { R"("a\n\"b\"")", R"("a\n\"b\"")" },
        { R"("cost: \$5")", R"("cost: $5")" },
        { "\"\"", "\"\"" },
        { "$\"a{x}b\"", "(interpolate \"a\" x \"b\")" },
        { "$\"{f \"x\" (a + 1)}{{y}}\"", "(interpolate (call f \"x\" (+ a 1)) \"{y}\")" },
        { "$\"\"", "(interpolate)" },
        // A dollar sign is text where no shell would replace anything, and behind a backslash.
        { "\"$ $10 $0 $-a$\"", "\"$ $10 $0 $-a$\"" },
        { R"("\$a \\ \`")", R"("$a \\ `")" },
        { "$\"$ $5 $? $ü {x}$\"", "(interpolate \"$ $5 $? $ü \" x \"$\")" },
        { R"($"\${x} \$y \`z\` \$\{\} \\q")", R"((interpolate "$" x " $y `z` ${} \\q"))" },
        { R"('\d \u{41}')", R"("\\d \\u{41}")" },
        { "$\"{ { a = 1 } }\"", "(interpolate (record (a 1)))" },
    })));
}

TEST_CASE("A character can be written as its code point", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { R"("\u{41}")", "\"A\"" },
        { R"("a\u{e9}b\u{20AC}c\u{01F600}")", "\"a\u00E9b\u20ACc\U0001F600\"" },
        { R"("\u{d7ff}\u{e000}\u{10ffff}")", "\"\uD7FF\uE000\U0010FFFF\"" },
        { R"("\u{22}\u{24}x\u{5c}n")", R"("\"$x\\n")" },
        { R"("\u{41}}")", "\"A}\"" },
        { R"("\\u{41}")", R"("\\u{41}")" },
        { R"($"\u{41}")", "(interpolate \"A\")" },
        { R"($"a\u{e9}\u{42}b\u{43}")", "(interpolate \"a\u00E9BbC\")" },
        { R"($"{x}\u{41}{y}\u{42}")", "(interpolate x \"A\" y \"B\")" },
        { R"($"\u{41}{{\u{7b}}}\n{x}")", R"((interpolate "A{{}\n" x))" },
        { "$\"\\u{41}\n\\u{42}\n{x}\"", R"((interpolate "A\nB\n" x))" },
        { R"($"\\u{x}\\\u{41}")", R"((interpolate "\\u" x "\\A"))" },
        { R"($"{f "\u{41}"}")", "(interpolate (call f \"A\"))" },
        { R"([{ a = $"\u{41}"; b = (1, $"\u{42}{x}") }])",
          R"((list (record (a (interpolate "A")) (b (tuple 1 (interpolate "B" x))))))" },
        { R"(& a $"\u{41}b"c "\u{43}")", R"((command (run a (word (interpolate "Ab") c) (word "C"))))" },
        { R"(f $"\u{41}" 'b')", R"((call f (interpolate "A") "b"))" },
    })));
}

TEST_CASE("Tuples, lists and records", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { "(1, 2)", "(tuple 1 2)" },
        { "((1, 2), 3)", "(tuple (tuple 1 2) 3)" },
        { "[]", "(list)" },
        { "[1; 2; 3;]", "(list 1 2 3)" },
        { "[1, 2]", "(list 1 2)" },
        { "seq {}", "(seq (block))" },
        { "[for x in xs when p x -> x]", "(comprehension x xs (call p x) x)" },
        { "[for x in xs -> x * 2]", "(comprehension x xs (* x 2))" },
        { "[for (a, b) in xs -> for c in 1..a -> c + b]",
          "(comprehension (tuple a b) xs c (range 1 a) (+ c b))" },
        { "{ a = 1; b = f x }", "(record (a 1) (b (call f x)))" },
        { "{ type = 1 }", "(record (type 1))" },
        { "{ x; y }", "(record (x) (y))" },
        { "{ r with a = 1 }", "(update r (a 1))" },
        { "{ f x with a = 1; b = 2; }", "(update (call f x) (a 1) (b 2))" },
        { "{ let x = 1; x + 1 }", "(block (let x 1) (+ x 1))" },
        { "{ f x }", "(block (call f x))" },
        { "Some { a = 1 }", "(call Some (record (a 1)))" },
        { "seq { yield 1; yield! xs }", "(seq (block (yield 1) (yield! xs)))" },
    })));
}

TEST_CASE("A placeholder makes a function", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { "(_ + 1)", "(lambda _ (+ _ 1))" },
        { "(_ * _ + _)", "(lambda _ (+ (* _ _) _))" },
        { "(_)", "(lambda _ _)" },
        { "(_.a, _.b)", "(lambda _ (tuple (. _ a) (. _ b)))" },
        { "_ > 2", "(lambda _ (> _ 2))" },
        { "f _ 3", "(lambda _ (call f _ 3))" },
        { "ps |> sortBy _.pid |> map _.name",
          "(|> (|> ps (call sortBy (lambda _ (. _ pid)))) (call map (lambda _ (. _ name))))" },
        { "filter (_.status |> contains 'M')",
          "(call filter (lambda _ (|> (. _ status) (call contains \"M\"))))" },
        { "_ + 1 >> _ * 2", "(>> (lambda _ (+ _ 1)) (lambda _ (* _ 2)))" },
        // In parentheses, an argument that starts with a `_` is a function of its own only in the stages of
        // a pipe whose first value has no `_`.
        { "(xs |> map _.name)", "(|> xs (call map (lambda _ (. _ name))))" },
        { "(xs |> filter (_.a > 1) |> map _.b)",
          "(|> (|> xs (call filter (lambda _ (> (. _ a) 1)))) (call map (lambda _ (. _ b))))" },
        { "(xs |> map _.a.b |> f _[0])",
          "(|> (|> xs (call map (lambda _ (. (. _ a) b)))) (call f (lambda _ (index _ 0))))" },
        { "(filter (_ > 1) xs |> map _.a >> g _.b)",
          "(|> (call filter (lambda _ (> _ 1)) xs) (>> (call map (lambda _ (. _ a))) (call g (lambda _ (. _ "
          "b)))))" },
        { "each (print _.names)", "(call each (lambda _ (call print (. _ names))))" },
        { "filter (abs _.x > 5)", "(call filter (lambda _ (> (call abs (. _ x)) 5)))" },
        { "filter (_.name |> startsWith _.prefix)",
          "(call filter (lambda _ (|> (. _ name) (call startsWith (. _ prefix)))))" },
        { "(_.a |> f _.b |> g _.c)", "(lambda _ (|> (|> (. _ a) (call f (. _ b))) (call g (. _ c))))" },
        { "(xs |> f (g _.a))", "(|> xs (call f (lambda _ (call g (. _ a)))))" },
        { "(xs |> f [g _.a])", "(lambda _ (|> xs (call f (list (call g (. _ a))))))" },
        { "xs |> map _.name", "(|> xs (call map (lambda _ (. _ name))))" },
        { "(add _ 1)", "(lambda _ (call add _ 1))" },
        { "(add (_.a) 1)", "(call add (lambda _ (. _ a)) 1)" },
        { "(add xs[_] 1)", "(lambda _ (call add (index xs _) 1))" },
        { "xs |> filter (_ != 0)", "(|> xs (call filter (lambda _ (!= _ 0))))" },
        { "each (print _) xs", "(call each (lambda _ (call print _)) xs)" },
    })));
}

TEST_CASE("Constructs on one line", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { "if a then b elif c then d else e", "(if a b (if c d e))" },
        { "if a then b", "(if a b)" },
        { "if a then x <- 1 else break", "(if a (<- x 1) (block (break)))" },
        { "1 + if a then b else c + 1", "(+ 1 (if a b (+ c 1)))" },
        { "fun x (y: i64) _ () -> x", "(lambda x (: y i64) _ () x)" },
        { "fun x (y: str): i64 -> x", "(lambda x (: y str) : i64 x)" },
        { "fun (a, b) -> a", "(lambda (tuple a b) a)" },
        { "match x with | 1 -> a | Some (y, _) when y > 1 -> b | _ -> c",
          "(match x (arm 1 a) (arm (Some (tuple y _)) when (> y 1) b) (arm _ c))" },
        { "match a, b with | None, \"x\" -> 1 | -1, true -> 2",
          "(match (tuple a b) (arm (tuple None \"x\") 1) (arm (tuple -1 true) 2))" },
        { "match c with | Color.Red -> 1", "(match c (arm Color.Red 1))" },
        { "try f x with | Ok v -> v | Error _ -> 0",
          "(try (call f x) with (arm (Ok v) v) (arm (Error _) 0))" },
        { "try f x finally g ()", "(try (call f x) finally (call g ()))" },
        { "let x = 5 in x + 1", "(in (let x 5) (+ x 1))" },
        { "f (let x = 5 in x)", "(call f (in (let x 5) x))" },
        { "while a do b", "(while a b)" },
        { "for i in 1..3 do print i", "(for i (range 1 3) (call print i))" },
        { "for (a, _) in xs do f a", "(for (tuple a _) xs (call f a))" },
        { "a; b; c", "a\nb\nc" },
        { "if a then b; c", "(if a b)\nc" },
    })));
}

TEST_CASE("Definitions", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { "let x = 5", "(let x 5)" },
        { "let x: i64 = 5", "(let x : i64 5)" },
        { "let mut x = 5", "(let mut x 5)" },
        { "let use f = g ()", "(let use f (call g ()))" },
        { "let manual f = g ()", "(let manual f (call g ()))" },
        { "let f () = 1", "(let f (()) 1)" },
        { "let f x (y: i64) (a, b): str = z", "(let f (x (: y i64) (tuple a b)) : str z)" },
        { "let f x ...xs = xs", "(let f (x ...xs) xs)" },
        { "let rec f x = g x", "(let rec f (x) (call g x))" },
        { "let rec f x = g x and g y = f y", "(let rec f (x) (call g x) and g (y) (call f y))" },
        { "let (a, b) = p", "(let (tuple a b) p)" },
        { "let a, b = p", "(let (tuple a b) p)" },
        { "let _ = p", "(let _ p)" },
        { "let requires = 1", "(let requires 1)" },
        { "let uses open = open", "(let uses (open) open)" },
        { "let X = 1", "(let X 1)" },
    })));
}

TEST_CASE("Ranges start at the first character of a node and end behind its last", "[frontend][parser]")
{
    CHECK(rangeOf("a + b") == range(1, 1, 1, 6));
    CHECK(rangeOf("a + b\n") == range(1, 1, 1, 6));
    CHECK(rangeOf("a + b # c\n") == range(1, 1, 1, 6));
    CHECK(rangeOf("(a, b)\n") == range(1, 1, 1, 7));
    CHECK(rangeOf("f 'x'\r\n") == range(1, 1, 1, 6));
    CHECK(rangeOf("\n  \nf [1\n  ]\n") == range(3, 1, 4, 4));
    CHECK(rangeOf("'a\nbc'\n") == range(1, 1, 2, 4));
    CHECK(rangeOf("\"a\nbc\"\n") == range(1, 1, 2, 4));
    // Columns count characters, not bytes.
    CHECK(rangeOf("'\u00FC' + b") == range(1, 1, 1, 8));

    auto const body = [](std::string_view source) {
        auto const result = parsed(source);
        return only<Let>(result.file).bindings.front().body->range;
    };
    CHECK(body("let inc x = x + 1") == range(1, 13, 1, 18));
    CHECK(body("let inc x = x + 1\n") == range(1, 13, 1, 18));
    CHECK(body("let inc x = x + 1\r\n") == range(1, 13, 1, 18));
    CHECK(body("let \u00FCb x = x + 1\n") == range(1, 12, 1, 17));
}

TEST_CASE("The parts of an expression have ranges of their own", "[frontend][parser]")
{
    auto const result = parsed("t.0.12 + n-1");
    auto const& sum = std::get<Binary>(only<ExprStmt>(result.file).expr->node);
    CHECK(sum.op == BinaryOp::Subtract);
    CHECK(sum.right->range == range(1, 12, 1, 13));
    auto const& inner = std::get<Binary>(sum.left->node);
    CHECK(inner.left->range == range(1, 1, 1, 7));
    CHECK(std::get<Field>(inner.left->node).base->range == range(1, 1, 1, 4));

    auto const text = parsed("$\"ab{c}\nd\"");
    auto const& parts = std::get<Interpolation>(only<ExprStmt>(text.file).expr->node).parts;
    REQUIRE(parts.size() == 3);
    CHECK(parts[0]->range == range(1, 3, 1, 5));
    CHECK(parts[1]->range == range(1, 6, 1, 7));
    CHECK(parts[2]->range == range(1, 8, 2, 2));
}

TEST_CASE("A minus knows whether it could start an option of a command", "[frontend][parser]")
{
    auto const [source, spacing] = GENERATE(table<char const*, OperatorSpacing>({
        { "ls -la", OperatorSpacing::TouchesRight },
        { "ls --all", OperatorSpacing::TouchesRight },
        { "n - a", OperatorSpacing::Plain },
        { "n- a", OperatorSpacing::Plain },
        { "n-1", OperatorSpacing::Plain },
        { "n -\n    a", OperatorSpacing::Plain },
        { "n +a", OperatorSpacing::Plain },
    }));
    CAPTURE(source);
    // In a definition, since the parser rejects `ls -la` as a statement.
    auto const result = parsed(std::format("let x = {}", source));
    REQUIRE(result.diagnostics.empty());
    CHECK(std::get<Binary>(only<Let>(result.file).bindings.front().body->node).spacing == spacing);
}

TEST_CASE("A bare field has a node for the name that it means", "[frontend][parser]")
{
    auto const expression = parsed("{ x; y = 1 }");
    auto const& fields = std::get<Record>(only<ExprStmt>(expression.file).expr->node).fields;
    CHECK(fields[0].form == FieldForm::Bare);
    CHECK(std::get<Name>(fields[0].value->node).name == "x");
    CHECK(fields[0].value->range == range(1, 3, 1, 4));
    CHECK(fields[1].form == FieldForm::WithValue);

    auto const definition = parsed("let { x; y = z } = r");
    auto const& target = only<Let>(definition.file).bindings.front().target;
    auto const& patterns = std::get<RecordPattern>(target->node).fields;
    CHECK(patterns[0].form == FieldForm::Bare);
    CHECK(std::get<NamePattern>(patterns[0].pattern->node).name == "x");
    CHECK(patterns[0].pattern->range == range(1, 7, 1, 8));
    CHECK(patterns[1].form == FieldForm::WithValue);
}

TEST_CASE("The names in a text that was skipped are kept", "[frontend][parser]")
{
    auto const checkNames = [](std::string_view source, std::string_view printed) {
        CAPTURE(source);
        auto const result = parsed(source);
        CHECK(isSound(result.file));
        CHECK(print(result.file) == printed);
    };
    checkNames("let rec f = )\nand g = 1\nlet h = 2", "(let rec f (error))\n(error g)\n(let h 2)");
    checkNames("let (a, ), c = 1", "(let (tuple a (error)) (error))\n(error c)");
    checkNames("type T = A | b | C | D of i64", "(type T (union (A) (b)))\n(error C D)");
    checkNames("type = A | B", "(type  (error))\n(error A B)");
    checkNames("type =\n    A of i64\n    | B", "(type  (error))\n(error A B)");
    checkNames("type = A", "(type  (error))\n(error)");
    checkNames("type = A || B |> C", "(type  (error))\n(error)");
    checkNames("let f x =\n    let y = )\n    let mut z = 2\n    y + z\nf 1",
               "(let f (x) (block (let y (error)) (error) (let mut z 2) (+ y z)))\n(call f 1)");
    checkNames("module M =\n    let a = ) || B == c\n    let b = 1",
               "(module M (block (let a (error)) (error) (let b 1)))");
    checkNames("module M =\n    let a = )\n    and b = 1\n    let c = 1",
               "(module M (block (let a (error)) (error b) (let c 1)))");
}

TEST_CASE("The names of a statement that is nested too deeply are kept", "[frontend][parser]")
{
    auto const [head, names] = GENERATE(table<char const*, char const*>({
        { "let f x = ", "(error f)" },
        { "let (a, { b; c = d }) = ", "(error a b d)" },
        { "let p with get () = ", "(error p)" },
        { "type T = { a: i64 } where ", "(error T)" },
        { "type T = | A | B where ", "(error T A B)" },
        { "module M =\n    let x = ", "(error M)" },
    }));
    CAPTURE(head);
    // Only one length makes an expression that is allowed in a statement that is not.
    auto const isCut = [&](std::size_t length) {
        auto source = std::string { head } + "1";
        for ([[maybe_unused]] auto const term: std::views::iota(std::size_t { 0 }, length))
            source += " + 1";
        return print(parsed(source).file) == names;
    };
    CHECK(std::ranges::any_of(std::views::iota(std::size_t { 250 }, std::size_t { 256 }), isCut));
}

TEST_CASE("Nodes are numbered from 0 without gaps", "[frontend][parser]")
{
    auto const* const source = GENERATE("",
                                        "let f x (y: i64) = (_ + x) |> { r with a = [y; ()] }",
                                        "match a, b with | Some 1, _ -> $\"a{b}\" | _ -> { let x = 1; x }",
                                        "let export X = 1",
                                        // Also after errors.
                                        "let f x = (x +\nlet g = 1\nf (let x = 1)\n{ a = }\nlet y = f x )");
    CAPTURE(source);
    CHECK(isSound(parsed(source).file));
}

TEST_CASE("The kind of a file's line breaks and a byte order mark change nothing", "[frontend][parser]")
{
    auto const lines = std::string_view { "let f x =\n    if x then\n        'a\nb'\n    else y\n\nf 1\n" };
    auto const* const printed = "(let f (x) (if x \"a\\nb\" y))\n(call f 1)";
    auto windows = std::string {};
    for (auto const character: lines)
        windows += character == '\n' ? std::string { "\r\n" } : std::string { character };

    checkSample({ .source = lines, .printed = printed });
    checkSample({ .source = windows, .printed = printed });
    auto const marked = "\uFEFF" + windows;
    checkSample({ .source = marked, .printed = printed });
    CHECK(parsed(marked).file.statements.front()->range == range(1, 1, 5, 11));
}
