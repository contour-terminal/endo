// SPDX-License-Identifier: Apache-2.0
// Blocks by indentation, and expressions over several lines.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <frontend/syntax/TestParser.hpp>

using namespace endo::frontend::syntax;
using testing::outcome;
using testing::Sample;

namespace
{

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
