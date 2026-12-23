// SPDX-License-Identifier: Apache-2.0
// Blocks by indentation, and expressions over several lines.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <format>
#include <optional>
#include <string>
#include <string_view>

#include <frontend/syntax/TestParser.hpp>

using namespace endo::frontend::syntax;
using testing::outcome;
using testing::Sample;

namespace
{

/// An expression whose last part could go on in the next line, and how it prints when it does, with `OP`
/// for the operator there.
struct Form
{
    std::string_view source;
    std::string_view printed;
    std::optional<std::string_view> printedInBrackets =
        std::nullopt; ///< The same directly in brackets, if that differs.
    std::optional<std::string_view> printedInBody =
        std::nullopt; ///< The same if the line is far enough right for a body on a line of its own.
};

/// Where an expression stands: what is around it in the source and in what is printed.
struct Context
{
    std::string_view before;
    std::string_view after;
    std::string_view printedBefore;
    std::string_view printedAfter;
};

/// Expressions to which a line that begins with an operator, and goes on with `z`, applies as a whole. Only
/// behind `in` the line can use the name, so there it is a part of the body.
constexpr auto Forms = std::to_array<Form>({
    { .source = "f a", .printed = "(OP (call f a) z)" },
    { .source = "a > 0", .printed = "(OP (> a 0) z)" },
    { .source = "a ?| b", .printed = "(OP (?| a b) z)" },
    { .source = "if a then b", .printed = "(OP (if a b) z)" },
    { .source = "if a then b else c", .printed = "(OP (if a b c) z)" },
    { .source = "if a then b else fun x -> x",
      .printed = "(OP (if a b (lambda x x)) z)",
      .printedInBrackets = "(if a b (lambda x (OP x z)))" },
    { .source = "if a then b else\n      c",
      .printed = "(OP (if a b c) z)",
      .printedInBody = "(if a b (OP c z))" },
    { .source = "if a then b > 0 else c == 0", .printed = "(OP (if a (> b 0) (== c 0)) z)" },
    { .source = "if a then b elif c then d else e", .printed = "(OP (if a b (if c d e)) z)" },
    { .source = "match a with | _ -> c", .printed = "(OP (match a (arm _ c)) z)" },
    { .source = "try a with | _ -> c", .printed = "(OP (try a with (arm _ c)) z)" },
    { .source = "try a finally c", .printed = "(OP (try a finally c) z)" },
    { .source = "fun x -> x", .printed = "(OP (lambda x x) z)", .printedInBrackets = "(lambda x (OP x z))" },
    { .source = "lazy a", .printed = "(OP (lazy a) z)" },
    { .source = "g (fun x -> x)", .printed = "(OP (call g (lambda x x)) z)" },
    { .source = "let x = a in b", .printed = "(in (let x a) (OP b z))" },
});

/// An indentation further right than everything else.
constexpr auto FarRight = std::size_t { 70 };

/// Checks that a source has no errors and prints as expected.
void checkSample(Sample const& sample)
{
    CAPTURE(sample.source);
    CHECK(outcome(sample.source) == sample.printed);
}

} // namespace

TEST_CASE("A body is a block by its indentation", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { R"(
let f x =
    let y = x + 1
    y * 2
f 1
)",
          "(let f (x) (block (let y (+ x 1)) (* y 2)))\n(call f 1)" },
        { R"(
let f x =
  let g y =
    let z = y
    z
  g x
let h = f
)",
          "(let f (x) (block (let g (y) (block (let z y) z)) (call g x)))\n(let h f)" },
        { R"(
if a then
    b
    c
elif d then
    e
else
    f
g
)",
          "(if a (block b c) (if d e f))\ng" },
        { R"(
if a then b
else c
)",
          "(if a b c)" },
        { R"(
if a then
    if b then c
else d
)",
          "(if a (if b c) d)" },
        { R"(
let f x =
    match x with
    | 1 -> a
    | 2 ->
        b
        c
    | _ ->
        match y with
        | 3 -> d
        | _ -> e
    | 4 -> g
f 1
)",
          "(let f (x) (match x (arm 1 a) (arm 2 (block b c)) (arm _ (match y (arm 3 d) (arm _ e))) (arm 4 "
          "g)))"
          "\n(call f 1)" },
        { R"(
match x with
| Some v -> print v
| None -> print 0
print 1
)",
          "(match x (arm (Some v) (call print v)) (arm None (call print 0)))\n(call print 1)" },
        { R"(
while a do
    b
    if c then break
for x in xs do
    f x
    continue
)",
          "(while a (block b (if c (block (break)))))\n(for x xs (block (call f x) (continue)))" },
        { R"(
try
    a
    b
with
| Error e -> c
try
    a
finally
    b
)",
          "(try (block a b) with (arm (Error e) c))\n(try a finally b)" },
        { R"(
let rec f x =
    g x
and g x =
    f x
)",
          "(let rec f (x) (call g x) and g (x) (call f x))" },
        { R"(
let x = lazy
    a
    b
)",
          "(let x (lazy (block a b)))" },
        { R"(
let f x =
    a; b
    c
)",
          "(let f (x) (block a b c))" },
        { R"(
let r = let x = 1
        x + 1
r
)",
          "(let r (block (let x 1) (+ x 1)))\nr" },
        { R"(
let f x
    y
  =
    x
)",
          "(let f (x y) x)" },
    })));
}

TEST_CASE("The body of 'in' may start in the column of the 'let'", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { R"(
let r =
    let a = 1 in
        let b = 2 in a + b
print r
)",
          "(let r (in (let a 1) (in (let b 2) (+ a b))))\n(call print r)" },
        { R"(
let r =
    let a = 1 in
    let b = 2 in
    a + b
)",
          "(let r (in (let a 1) (in (let b 2) (+ a b))))" },
        { R"(
let r = let f x = if x then 0
else g x in f 5
r
)",
          "(let r (in (let f (x) (if x 0 (call g x))) (call f 5)))\nr" },
        { R"(
let r = let x = 5 in
    x + 1
)",
          "(let r (in (let x 5) (+ x 1)))" },
    })));
}

TEST_CASE("A line continues the one above if it is indented further or starts with an operator",
          "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { R"(
let r =
    xs
    |> map f
    |> sum
r
)",
          "(let r (|> (|> xs (call map f)) sum))\nr" },
        { R"(
xs
|> map f
  |> sum
)",
          "(|> (|> xs (call map f)) sum)" },
        { R"(
let r = a
        && b
    || c
)",
          "(let r (|| (&& a b) c))" },
        { R"(
let r =
    x |>
    f |>
    g
5 |>
f
)",
          "(let r (|> (|> x f) g))\n(|> 5 f)" },
        { R"(
f a
  b
  -1
f c
)",
          "(call f a b -1)\n(call f c)" },
        { R"(
let r = a +
    b
)",
          "(let r (+ a b))" },
        { R"(
x
    .name
)",
          "(. x name)" },
    })));
}

TEST_CASE("In brackets only the brackets count", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { R"(
f (
a + b
)
g
)",
          "(call f (+ a b))\ng" },
        { R"(
let xs = [
    1;
    2
]
xs
)",
          "(let xs (list 1 2))\nxs" },
        { R"(
    f [
      1
  ]
)",
          "(call f (list 1))" },
        { R"(
print (fold 0 (fun acc x ->
    if x > acc then x
    else acc) xs)
)",
          "(call print (call fold 0 (lambda acc x (if (> x acc) x acc)) xs))" },
        { R"(
print (if a then b
  else c)
)",
          "(call print (if a b c))" },
        { R"(
let r = xs |> map (fun x ->
    let y = x
    y
)
r
)",
          "(let r (|> xs (call map (lambda x (block (let y x) y)))))\nr" },
        { R"(
[fun x ->
    x; 2]
)",
          "(list (lambda x x) 2)" },
    })));
}

TEST_CASE("In braces a new line starts a field or statement", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { R"(
let r = { a = 1
          b = f
              x }
)",
          "(let r (record (a 1) (b (call f x))))" },
        { R"(
let r = {
    a = 1
    b =
        2;
    c = 3
}
r
)",
          "(let r (record (a 1) (b 2) (c 3)))\nr" },
        { R"(
{ r with
    a = 1
    b = 2 }
)",
          "(update r (a 1) (b 2))" },
        { R"(
let s = seq {
    yield 1
    yield 2
}
s
)",
          "(let s (seq (block (yield 1) (yield 2))))\ns" },
        { R"(
{ let x = 1
  x }
)",
          "(block (let x 1) x)" },
    })));
}

TEST_CASE("Comments and empty lines take no part in the layout", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { R"(
let f x =
# a comment

    let y = x // another
                (* and
one more *)
    (* here *) y
(* here *) f 1
)",
          "(let f (x) (block (let y x) y))\n(call f 1)" },
        { R"(
f a (* over
lines *) b
f c
)",
          "(call f a b)\n(call f c)" },
        { R"(
(* over
   lines *) f a
f b
)",
          "(call f a)\n(call f b)" },
        { "(* only (* a *) comment *)", "" },
        { "", "" },
        { "\n\n", "" },
    })));
}

TEST_CASE("An arm belongs to the match whose arms begin in its column", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { R"(
match a with
| 0 -> match b with
       | 0 -> "00"
       | _ -> "0x"
| _ -> "xx"
)",
          R"((match a (arm 0 (match b (arm 0 "00") (arm _ "0x"))) (arm _ "xx")))" },
        { R"(
match a with
| 0 -> try b with
       | Error 0 -> match c with
                    | 1 -> d
                    | 2 -> e
       | Error _ -> f
| _ -> g
)",
          "(match a (arm 0 (try b with (arm (Error 0) (match c (arm 1 d) (arm 2 e))) (arm (Error _) f))) "
          "(arm _ g))" },
        // Three levels end at once.
        { R"(
match a with
| 0 -> match b with
       | 0 -> match c with
              | 0 -> x
| _ -> y
)",
          "(match a (arm 0 (match b (arm 0 (match c (arm 0 x))))) (arm _ y))" },
        // Arms on the line of their match do not count; the next line decides.
        { R"(
match a with | 0 -> match b with | 1 -> x
                                 | 2 -> y
)",
          "(match a (arm 0 (match b (arm 1 x) (arm 2 y))))" },
        { R"(
match a with
| 0 -> match b with | 1 -> x | 2 -> y
| _ -> z
)",
          "(match a (arm 0 (match b (arm 1 x) (arm 2 y))) (arm _ z))" },
        // Bodies that are blocks.
        { R"(
match a with
| 0 ->
    match b with
    | 0 ->
        x
        y
    | _ -> z
| _ ->
    w
)",
          "(match a (arm 0 (match b (arm 0 (block x y)) (arm _ z))) (arm _ w))" },
        { R"(
match a with
| 0 ->
    let r = match b with
            | 0 -> x
            | _ -> y
    r
| _ -> z
)",
          "(match a (arm 0 (block (let r (match b (arm 0 x) (arm _ y))) r)) (arm _ z))" },
        // Through `if`, `fun` and `try`.
        { R"(
match a with
| 0 -> if p then match b with
                 | 0 -> x
                 | _ -> y
       else z
| _ -> w
)",
          "(match a (arm 0 (if p (match b (arm 0 x) (arm _ y)) z)) (arm _ w))" },
        { R"(
match a with
| 0 -> fun v -> match v with
                | 0 -> x
| _ -> y
)",
          "(match a (arm 0 (lambda v (match v (arm 0 x)))) (arm _ y))" },
        { R"(
if p then
    try match a with
        | 0 -> x
        | _ -> y
    with
    | Error e -> z
else w
)",
          "(if p (try (match a (arm 0 x) (arm _ y)) with (arm (Error e) z)) w)" },
        { R"(
if p then
    try
        match a with
        | 0 -> try b with
               | Error _ -> match c with
                            | 1 -> d
               | Ok _ -> e
        | 1 ->
            match c with
            | 1 -> f
        | _ -> g
    with
    | Error e -> h
    |> i
else
    j
|> k
)",
          "(|> (if p (|> (try (match a (arm 0 (try b with (arm (Error _) (match c (arm 1 d))) (arm (Ok _) "
          "e))) (arm 1 (match c (arm 1 f))) (arm _ g)) with (arm (Error e) h)) i) j) k)" },
        // Brackets start anew.
        { R"(
match a with
| 0 -> (match b with
| 0 -> x
| _ -> y)
| _ -> z
)",
          "(match a (arm 0 (match b (arm 0 x) (arm _ y))) (arm _ z))" },
        { R"(
f (match a with
   | 0 -> match b with
          | 0 -> x
   | _ -> y)
)",
          "(call f (match a (arm 0 (match b (arm 0 x))) (arm _ y)))" },
        { R"(
let r = { v = match a with
              | 0 -> match b with
                     | 0 -> x
              | _ -> y
          w = 1 }
)",
          "(let r (record (v (match a (arm 0 (match b (arm 0 x))) (arm _ y))) (w 1)))" },
    })));
}

TEST_CASE("An else belongs to the if that its column fits", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { "if a then if b then c\nelse d", "(if a (if b c) d)" },
        { "if a then\n  if b then c\n  else d", "(if a (if b c d))" },
        { "let x = if a then 1\n    else 2", "(let x (if a 1 2))" },
        { "let x = if a then 1\nelse 2", "(let x (if a 1 2))" },
        { "if a then if b then c else d", "(if a (if b c d))" },
        { "if a then if b then c else d\nelse e", "(if a (if b c d) e)" },
        { "if a then if b then c\n          else d", "(if a (if b c d))" },
        { "if a then if b then c\n          else d\nelse e", "(if a (if b c d) e)" },
        { "if a then if b then c\nelif d then e\nelse f", "(if a (if b c) (if d e f))" },
        { "if a then if b then c\n          elif d then e\nelse f", "(if a (if b c (if d e)) f)" },
        { "let x = if a then if b then 1\n        else 2", "(let x (if a (if b 1) 2))" },
        // Neither fits, so the inner one takes it.
        { "let x = if a then if b then 1\n    else 2", "(let x (if a (if b 1 2)))" },
        // An `if` that has its `else` is no longer open.
        { "if a then b\nelse if c then d\nelse e", "(if a b (if c d e))" },
        { "if a then b\nelse if c then if d then e\nelse f", "(if a b (if c (if d e f)))" },
        // Through other constructs.
        { "if a then match x with | 1 -> if b then c\nelse d", "(if a (match x (arm 1 (if b c))) d)" },
        { "if a then while b do if c then d\nelse e", "(if a (block (while b (if c d))) e)" },
        { "if a then\n    let y = if b then c\n    else d\n", "(if a (block (let y (if b c))) d)" },
        // In brackets, only what stands in them counts.
        { "if a then (if b then c\nelse d)", "(if a (if b c d))" },
        { "if a then (if b then c\nelse d)\nelse e", "(if a (if b c d) e)" },
        { "f (if a then if b then c\n   else d)", "(call f (if a (if b c) d))" },
    })));
}

TEST_CASE("A line that begins with an operator applies to the statement in its column", "[frontend][parser]")
{
    // The same after a body on the line and after a block.
    checkSample(GENERATE(values<Sample>({
        { "if a then b\nelse c\n|> f", "(|> (if a b c) f)" },
        { "if a then b\nelse\n    c\n|> f", "(|> (if a b c) f)" },
        { "if a then b\n|> f", "(|> (if a b) f)" },
        { "if a then\n    b\n|> f", "(|> (if a b) f)" },
        { "if a then b else c\n&& d", "(&& (if a b c) d)" },
        { "if a then b else\n    c\n&& d", "(&& (if a b c) d)" },
        { "if a then b else c\n|| d", "(|| (if a b c) d)" },
        { "if a then b else\n    c\n|| d", "(|| (if a b c) d)" },
        { "match a with\n| 0 -> b\n| _ -> c\n|> f", "(|> (match a (arm 0 b) (arm _ c)) f)" },
        { "match a with\n| 0 -> b\n| _ ->\n    c\n|> f", "(|> (match a (arm 0 b) (arm _ c)) f)" },
        { "try a with\n| _ -> b\n|> f", "(|> (try a with (arm _ b)) f)" },
        { "try a with\n| _ ->\n    b\n|> f", "(|> (try a with (arm _ b)) f)" },
        { "try a finally b\n|> f", "(|> (try a finally b) f)" },
        { "try a finally\n    b\n|> f", "(|> (try a finally b) f)" },
        { "fun x -> x\n|> f", "(|> (lambda x x) f)" },
        { "fun x ->\n    x\n|> f", "(|> (lambda x x) f)" },
        { "a ?| b\n|> f", "(|> (?| a b) f)" },
        { "a ?|\n    b\n|> f", "(|> (?| a b) f)" },
        { "a ?| b\n&& c", "(&& (?| a b) c)" },
        { "let r = if a then b else c\n|> f\nr", "(let r (|> (if a b c) f))\nr" },
        { "let r =\n    if a then b else c\n    |> f\nr", "(let r (|> (if a b c) f))\nr" },
        { "let r =\n    if a then b\n    else\n        c\n    |> f\nr", "(let r (|> (if a b c) f))\nr" },
        // Several bodies end at once, and several such lines follow each other.
        { "if a then b else fun x -> x ?| c\n|> f\n|> g", "(|> (|> (if a b (lambda x (?| x c))) f) g)" },
        { "match a with\n| 0 -> if b then c\n       else d\n|> f", "(|> (match a (arm 0 (if b c d))) f)" },
        { "x <- if a then b else c\n|> f", "(<- x (|> (if a b c) f))" },
        // What stands behind `in` can use the name, so it is part of the body.
        { "let a = 1 in b\n|> f a", "(in (let a 1) (|> b (call f a)))" },
        { "let a = 1 in\n    b\n|> f a", "(in (let a 1) (|> b (call f a)))" },
        { "let a = 1 in\nb\n|> f a", "(in (let a 1) (|> b (call f a)))" },
        { "let a = 1 in if b then c else d\n|> f a", "(in (let a 1) (|> (if b c d) (call f a)))" },
        // A condition is not complete, so nothing else can be meant.
        { "if a then if b\n&& c then d", "(if a (if (&& b c) d))" },
    })));
}

TEST_CASE("A line that begins with an operator belongs to a body on lines of its own", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        // The body's own column.
        { "if a then b\nelse c\n     |> f", "(|> (if a b c) f)" },
        { "if a then b\nelse\n    c\n    |> f", "(if a b (|> c f))" },
        { "match a with\n| _ -> c\n       |> f", "(|> (match a (arm _ c)) f)" },
        { "match a with\n| _ ->\n    c\n    |> f", "(match a (arm _ (|> c f)))" },
        { "try a with\n| _ -> c\n       |> f", "(|> (try a with (arm _ c)) f)" },
        { "try a finally\n    c\n    |> f", "(try a finally (|> c f))" },
        { "try a finally c\n              |> f", "(|> (try a finally c) f)" },
        { "fun x -> x\n         |> f", "(|> (lambda x x) f)" },
        { "fun x ->\n    x\n    |> f", "(lambda x (|> x f))" },
        { "a ?| b\n     |> f", "(|> (?| a b) f)" },
        { "a ?|\n    b\n    |> f", "(?| a (|> b f))" },
        { "a ?| b\n     || c", "(|| (?| a b) c)" },
        // A body that begins on the line of its opener never takes such a line.
        { "match a with\n| 0 ->\n    c\n    |> f\n| _ -> d", "(match a (arm 0 (|> c f)) (arm _ d))" },
        { "match a with\n| 0 ->\n    if b then c else d\n    |> f\n| _ -> e",
          "(match a (arm 0 (|> (if b c d) f)) (arm _ e))" },
        { "if a then b else lazy c\n                      |> f", "(|> (if a b (lazy c)) f)" },
        { "let r = if a then b else c\n    |> f", "(let r (|> (if a b c) f))" },
        { "let g = fun x -> x\n    |> f", "(let g (|> (lambda x x) f))" },
        { "let r = a ?| b\n    |> f", "(let r (|> (?| a b) f))" },
        { "if a then b\nelse c\n  |> f", "(|> (if a b c) f)" },
        { "if a then b\nelse if d then e else c\n  |> f", "(|> (if a b (if d e c)) f)" },
        // The column of the `else` or of the arms does not matter either.
        { "let r = if a then b\n        else c\n        |> f", "(let r (|> (if a b c) f))" },
        { "let r = if a then b\n        else c\n    |> f", "(let r (|> (if a b c) f))" },
        { "let r = match a with\n        | 0 -> b\n        | _ -> c\n        |> f",
          "(let r (|> (match a (arm 0 b) (arm _ c)) f))" },
        { "let r = match a with\n        | 0 -> b\n        | _ -> match d with\n               | _ -> c\n"
          "               |> f",
          "(let r (|> (match a (arm 0 b) (arm _ (match d (arm _ c)))) f))" },
        { "if a then b else let x = 1 in x\n    |> f x", "(|> (if a b (in (let x 1) x)) (call f x))" },
        // The text of a string does not start a line.
        { "let r = if a == \"\n\" then b else c\n    |> f", "(let r (|> (if (== a \"\\n\") b c) f))" },
    })));
}

TEST_CASE("A line that begins with an operator means the same at every indentation", "[frontend][parser]")
{
    // The value of a definition starts on its line, on a line of its own, and on one further right.
    auto const& [value, printed] = GENERATE(values<Sample>({
        { "a ?| b\n  |> f", "(|> (?| a b) f)" },
        { "a ?| b\n  && c", "(&& (?| a b) c)" },
        { "a ?| b\n  || c", "(|| (?| a b) c)" },
        { "x <- a ?| b\n  |> f", "(<- x (|> (?| a b) f))" },
        { "if a then b else c\n  |> f", "(|> (if a b c) f)" },
        { "match a with | _ -> c\n  |> f", "(|> (match a (arm _ c)) f)" },
        { "try a with | _ -> c\n  |> f", "(|> (try a with (arm _ c)) f)" },
        { "try a finally c\n  |> f", "(|> (try a finally c) f)" },
        { "fun x -> x\n  |> f", "(|> (lambda x x) f)" },
    }));
    auto const indentation = GENERATE(std::string_view { "" }, "\n    ", "\n            ");

    auto source = std::string { "let r = " };
    source += indentation;
    auto const lineBreak = value.find('\n');
    source += value.substr(0, lineBreak);
    source += indentation.empty() ? "\n    " : indentation;
    source += value.substr(lineBreak + 1);
    CAPTURE(source);
    CHECK(outcome(source) == std::format("(let r {})", printed));
}

TEST_CASE("A line that begins with an operator applies to a whole condition", "[frontend][parser]")
{
    // Behind the operator stands `z`. Each form is one value, to which the whole line applies; only behind
    // `in` the line can use the name, so there it is a part of the body, also at every indentation.
    constexpr auto Contexts = std::to_array<Context>({
        { .before = "", .after = "", .printedBefore = "", .printedAfter = "" },
        { .before = "let r = ", .after = "", .printedBefore = "(let r ", .printedAfter = ")" },
        { .before = "assert ", .after = "", .printedBefore = "(assert ", .printedAfter = ")" },
        { .before = "assume ",
          .after = " because \"q\"",
          .printedBefore = "(assume ",
          .printedAfter = " \"q\")" },
        { .before = "let h y\n  requires ",
          .after = "\n  = 1",
          .printedBefore = "(let h (y) (requires ",
          .printedAfter = ") 1)" },
        { .before = "let h y\n  requires\n    ",
          .after = "\n  = 1",
          .printedBefore = "(let h (y) (requires ",
          .printedAfter = ") 1)" },
        { .before = "let h y requires ",
          .after = " = 1",
          .printedBefore = "(let h (y) (requires ",
          .printedAfter = ") 1)" },
        { .before = "let h y\n  ensures ",
          .after = "\n  ensures p\n  = 1",
          .printedBefore = "(let h (y) (ensures ",
          .printedAfter = ") (ensures p) 1)" },
        { .before = "let h y\n  decreases ",
          .after = "\n  = 1",
          .printedBefore = "(let h (y) (decreases ",
          .printedAfter = ") 1)" },
        { .before = "while q do\n  invariant ",
          .after = "\n  p",
          .printedBefore = "(while q (invariant ",
          .printedAfter = ") p)" },
        { .before = "while q do\n  invariant ",
          .after = "\n  decreases p\n  p",
          .printedBefore = "(while q (invariant ",
          .printedAfter = ") (decreases p) p)" },
        { .before = "for y in q do\n  decreases ",
          .after = "\n  p",
          .printedBefore = "(for y q (decreases ",
          .printedAfter = ") p)" },
        { .before = "type T = i64 where ",
          .after = "",
          .printedBefore = "(type T i64 where ",
          .printedAfter = ")" },
        { .before = "type T = i64\n  where ",
          .after = "",
          .printedBefore = "(type T i64 where ",
          .printedAfter = ")" },
        { .before = "type T = { a: i64 } where ",
          .after = "",
          .printedBefore = "(type T (record (: a i64)) where ",
          .printedAfter = ")" },
        { .before = "let h (y: i64 where ",
          .after = ") = 1",
          .printedBefore = "(let h ((: y (where i64 ",
          .printedAfter = "))) 1)" },
        { .before = "let h y: i64 where ",
          .after = " = 1",
          .printedBefore = "(let h (y) : (where i64 ",
          .printedAfter = ") 1)" },
        { .before = "match q with\n| A when ",
          .after = " -> 1",
          .printedBefore = "(match q (arm A when ",
          .printedAfter = " 1))" },
        { .before = "if ", .after = " then p", .printedBefore = "(if ", .printedAfter = " p)" },
        { .before = "if q then 1\nelif ",
          .after = " then p",
          .printedBefore = "(if q 1 (if ",
          .printedAfter = " p))" },
        { .before = "while ", .after = " do p", .printedBefore = "(while ", .printedAfter = " p)" },
        { .before = "for y in ", .after = " do p", .printedBefore = "(for y ", .printedAfter = " p)" },
        { .before = "match ",
          .after = " with | _ -> 1",
          .printedBefore = "(match ",
          .printedAfter = " (arm _ 1))" },
    });
    auto const op = GENERATE(std::string_view { "|>" }, "&&", "||");
    auto const indentation = GENERATE(std::string_view { "\n  " }, "\n   ", "\n    ");

    for (auto const& context: Contexts)
        for (auto const& form: Forms)
        {
            auto const source =
                std::format("{}{}{}{} z{}", context.before, form.source, indentation, op, context.after);
            auto printed = std::string { form.printed };
            printed.replace(printed.find("OP"), 2, op);
            CAPTURE(source);
            CHECK(outcome(source)
                  == std::format("{}{}{}", context.printedBefore, printed, context.printedAfter));
        }
}

TEST_CASE("A line that begins with an operator applies to all that stands in brackets", "[frontend][parser]")
{
    constexpr auto Brackets = std::to_array<Context>({
        { .before = "(", .after = ")", .printedBefore = "", .printedAfter = "" },
        { .before = "f (", .after = ")", .printedBefore = "(call f ", .printedAfter = ")" },
        { .before = "f q (", .after = ") q", .printedBefore = "(call f q ", .printedAfter = " q)" },
        { .before = "[", .after = "]", .printedBefore = "(list ", .printedAfter = ")" },
        { .before = "[p; ", .after = "; q]", .printedBefore = "(list p ", .printedAfter = " q)" },
        { .before = "(", .after = ", q)", .printedBefore = "(tuple ", .printedAfter = " q)" },
        { .before = "(p, ", .after = ")", .printedBefore = "(tuple p ", .printedAfter = ")" },
        { .before = "{ v = ", .after = " }", .printedBefore = "(record (v ", .printedAfter = "))" },
        { .before = "{ v = ",
          .after = "\n w = q }",
          .printedBefore = "(record (v ",
          .printedAfter = ") (w q))" },
        { .before = "{ p with v = ", .after = " }", .printedBefore = "(update p (v ", .printedAfter = "))" },
        { .before = "xs[", .after = "]", .printedBefore = "(index xs ", .printedAfter = ")" },
        { .before = "(fun y -> ", .after = ")", .printedBefore = "(lambda y ", .printedAfter = ")" },
        { .before = "(fun y ->\n    ", .after = ")", .printedBefore = "(lambda y ", .printedAfter = ")" },
        { .before = "f (fun v -> if q then p else fun y -> ",
          .after = ")",
          .printedBefore = "(call f (lambda v (if q p (lambda y ",
          .printedAfter = "))))" },
        { .before = "(if ", .after = " then p)", .printedBefore = "(if ", .printedAfter = " p)" },
    });
    constexpr auto Places = std::to_array<Context>({
        { .before = "", .after = "", .printedBefore = "", .printedAfter = "" },
        { .before = "let r = ", .after = "", .printedBefore = "(let r ", .printedAfter = ")" },
        { .before = "assert ", .after = "", .printedBefore = "(assert ", .printedAfter = ")" },
        { .before = "let h y\n  requires ",
          .after = "\n  ensures p\n  = 1",
          .printedBefore = "(let h (y) (requires ",
          .printedAfter = ") (ensures p) 1)" },
        { .before = "let h y\n  ensures ",
          .after = "\n  = 1",
          .printedBefore = "(let h (y) (ensures ",
          .printedAfter = ") 1)" },
        { .before = "let h y\n  decreases ",
          .after = "\n  = 1",
          .printedBefore = "(let h (y) (decreases ",
          .printedAfter = ") 1)" },
        { .before = "while q do\n  invariant ",
          .after = "\n  p",
          .printedBefore = "(while q (invariant ",
          .printedAfter = ") p)" },
        { .before = "type T = i64 where ",
          .after = "",
          .printedBefore = "(type T i64 where ",
          .printedAfter = ")" },
    });
    auto const op = GENERATE(std::string_view { "|>" }, "&&", "||");
    // Further left than everything, further right than the start, and further right than everything.
    auto const indentation = GENERATE(as<std::size_t> {}, 0, 5, FarRight);

    for (auto const& place: Places)
        for (auto const& bracket: Brackets)
            for (auto const& form: Forms)
            {
                auto const source = std::format("{}{}{}\n{}{} z{}{}",
                                                place.before,
                                                bracket.before,
                                                form.source,
                                                std::string(indentation, ' '),
                                                op,
                                                bracket.after,
                                                place.after);
                // Of a condition in brackets, a `fun` is a part like others.
                auto const isWhole = !form.printedInBrackets || bracket.before.ends_with("if ");
                auto const isInBody = indentation == FarRight && form.printedInBody;
                auto printed = std::string { isWhole ? form.printed : *form.printedInBrackets };
                if (isInBody)
                    printed = *form.printedInBody;
                printed.replace(printed.find("OP"), 2, op);
                auto const expected = std::format("{}{}{}{}{}",
                                                  place.printedBefore,
                                                  bracket.printedBefore,
                                                  printed,
                                                  bracket.printedAfter,
                                                  place.printedAfter);
                if (outcome(source) != expected)
                {
                    CAPTURE(source);
                    CHECK(outcome(source) == expected);
                }
            }
    SUCCEED();
}

TEST_CASE("A line that begins with an operator belongs to what is not complete in brackets",
          "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        // A `try` waits for its `with`, a definition has no value of its own, and neither has `assert`.
        { "(try\n   a\n   |> f\n with | _ -> b)", "(try (|> a f) with (arm _ b))" },
        { "(let x = if a then b else c\n && d in x)", "(in (let x (&& (if a b c) d)) x)" },
        { "(fun x ->\n   let r = x\n     |> f\n   r)", "(lambda x (block (let r (|> x f)) r))" },
        { "(fun x ->\n   assert if a then b else c\n     && d\n   x)",
          "(lambda x (block (assert (&& (if a b c) d)) x))" },
        { "(if p then\n   assert a\n     && b\n   c\n else d)", "(if p (block (assert (&& a b)) c) d)" },
        { "(fun x ->\n   for y in x do\n     y\n     |> f\n   x)",
          "(lambda x (block (for y x (|> y f)) x))" },
        { "seq { if p then\n        yield a\n          |> f }",
          "(seq (block (if p (block (yield (|> a f))))))" },
        // A body on lines of its own takes a line in its column, and one further left applies to everything.
        { "(match a with\n | A -> b\n | B ->\n     c\n     |> f)", "(match a (arm A b) (arm B (|> c f)))" },
        { "(match a with\n | A -> b\n | B ->\n     c\n    |> f)", "(|> (match a (arm A b) (arm B c)) f)" },
        { "(match m with\n  | A ->\n      ys\n      |> f\n  | B -> zs)",
          "(match m (arm A (|> ys f)) (arm B zs))" },
        { "(fun x ->\n    if p x then\n        x\n        |> print\n        log x)",
          "(lambda x (if (call p x) (block (|> x print) (call log x))))" },
        { "(fun x ->\n    if p x then\n        x\n    |> print)", "(lambda x (|> (if (call p x) x) print))" },
        { "(fun x ->\n    if p x then\n        x\n  |> print)", "(lambda x (|> (if (call p x) x) print))" },
        { "(fun y -> if a then b else c\n   && d)", "(lambda y (&& (if a b c) d))" },
        { "(lazy\n    a\n    |> f\n    b)", "(lazy (block (|> a f) b))" },
        // Several such lines at several levels.
        { "(fun x ->\n    (if a then\n        b\n        && c\n      || d)\n    |> f\n  |> g)",
          "(lambda x (|> (|> (|| (if a (&& b c)) d) f) g))" },
        { "(xs\n |> map (fun x ->\n     x\n     |> f\n     |> g)\n |> h)",
          "(|> (|> xs (call map (lambda x (|> (|> x f) g)))) h)" },
        // An operand may start in the column of its operator.
        { "(a\n &&\n b)", "(&& a b)" },
        { "(a\n || b &&\n c)", "(|| a (&& b c))" },
        { "(a\n |> f\n     b\n |> g)", "(|> (|> a (call f b)) g)" },
        { "(if a then b else (c\n   && d))", "(if a b (&& c d))" },
    })));
}

TEST_CASE("Lines that begin with an operator in brackets", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        { "(if a then b\n else c\n |> f)", "(|> (if a b c) f)" },
        { "(if a then b\n else\n     c\n |> f)", "(|> (if a b c) f)" },
        { "(if a then b else c\n |> f)", "(|> (if a b c) f)" },
        { "g (if a then b else c\n   |> f)", "(call g (|> (if a b c) f))" },
        { "(\n    if a then b\n    else c\n    |> f\n)", "(|> (if a b c) f)" },
        { "[x; if a then b else c\n    |> f]", "(list x (|> (if a b c) f))" },
        { "(x, if a then b else c\n    |> f)", "(tuple x (|> (if a b c) f))" },
        { "g (match a with\n   | 0 -> b\n   | _ -> c\n   |> f)",
          "(call g (|> (match a (arm 0 b) (arm _ c)) f))" },
        { "xs |> map (fun x -> x\n    |> f)", "(|> xs (call map (lambda x (|> x f))))" },
        { "xs |> map (fun x ->\n    x\n    |> f)", "(|> xs (call map (lambda x (|> x f))))" },
        { "xs |> map (fun x -> if a then b else c\n    |> f)",
          "(|> xs (call map (lambda x (|> (if a b c) f))))" },
        { "if a then b else (c\n|> f)", "(if a b (|> c f))" },
        { "if a then b else (c)\n|> f", "(|> (if a b c) f)" },
        { "let r = { v = if a then b else c\n          |> f }", "(let r (record (v (|> (if a b c) f))))" },
        { "{ if a then b\n  else c\n  |> f }", "(block (|> (if a b c) f))" },
    })));
}

TEST_CASE("Lines that no other test tells from their neighbours", "[frontend][parser]")
{
    checkSample(GENERATE(values<Sample>({
        // The inner block starts further left than the arms, so a line in the column of the arms is one.
        { "match x with\n    | A ->\n  if p then\n    & a\n    | B -> c",
          "(match x (arm A (if p (command (run a)))) (arm B c))" },
        // In brackets, a stage of a command may stand further left than the body.
        { "f (fun x ->\n      & a\n  | b)", "(call f (lambda x (command (run a) (run b))))" },
        { "[ let y = 1 in\n     & a\n   | b ]", "(list (in (let y 1) (command (run a) (run b))))" },
    })));
}
