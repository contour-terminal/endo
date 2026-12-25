---
title: Functions
description: Definitions, parameters, functions as values, placeholders, recursion and calls behind a dot.
---

# Functions

## Definitions

<!-- tests/docs/functions.endo -->
<!-- endo-no-check -->
```endo
uses console

let area (width: i32) (height: i32): i64 = i64 width * i64 height

println (area 2 3)
# => 6

let greeting () = "hello"

println (greeting ())
# => hello

let isLonger a b =
    let square (x: i16) = i64 x * i64 x
    square a > square b

println (isLonger 3 4)
# => false
```

- The parameters stand behind the name, separated by spaces. So do the arguments of a call: `area 2 3`. An
  argument that is itself a call needs parentheses: `println (area 2 3)`.
- The last expression is the result. There is no `return`.
- `let f () = …` defines a function without parameters, and `f ()` calls it. In a file, `f` alone is an error, or
  the function itself where a value is expected.
- Types can be left out where the body tells them, except for the [exported functions of a
  module](modules-and-imports.md#modules). An operator whose operands stay open uses `i64`, so
  `let next n = n + 1` works on `i64`.
- A parameter can be a pattern that always fits, as in `let sum (a, b) = a + b`, or `_` if it is not needed.
- There are no default values for parameters.
- A function can be defined inside of another one, and uses the names around it. A `let mut` around it is the
  exception, see [Variables and bindings](variables-and-bindings.md#names-that-change).

A function without an annotation that works for any type can be used with several, see [Type
parameters](type-system.md#type-parameters).

What a function does outside of itself, and what it demands and promises, stands between its signature and the `=`:
`uses`, `requires`, `ensures`, `decreases`, in this order. [Effects](effects.md) explains `uses` and `decreases`.
`endo check` reads the other two, but does not check yet whether they hold; see [What is
checked](index.md#what-is-checked).

## Functions as Values

<!-- tests/docs/function_values.endo -->
<!-- endo-no-check -->
```endo
uses console

let add (x: bigint) (y: bigint) = x + y
let double (x: bigint) = x * 2
let addFive = add 5

println (addFive 1)
# => 6

println (3 |> addFive |> double)
# => 16

let both = addFive >> double

println (both 3)
# => 16

println ([1; 2; 3] |> map (fun x -> x * x))
# => [1; 4; 9]

let isLong (limit: i64) = fun (word: str) -> byte_length word > limit

println (["tree"; "cat"] |> filter (isLong 3))
# => ["tree"]
```

- `fun x -> …` is a function without a name. `fun (x: i64) (y: i64) -> …` has two parameters with types.
- A call with fewer arguments than parameters gives a function that takes the rest. One with too many is an error.
- `x |> f` is `f x`, and `x |> f a` is `f a x`. So functions take the value that usually comes from a pipe last.
- `f >> g` is the function that calls `f` first and then `g`. `f << g` calls `g` first.
- This sample uses `bigint`, since nothing limits what the functions are called with. With `i64` it would do the
  same, and `endo check` would count more places that need a proof.

A block of code that is passed to a function is written with `fun () ->`:

<!-- endo-no-check -->
```endo
uses console, clock

let elapsed = time fun () ->
    println "working"

println (elapsed >= 0ms)
# => true
```

The form `time { … }` of the old language does not exist any more.

## Placeholders

<!-- tests/docs/placeholders.endo -->
<!-- endo-no-check -->
```endo
uses console

type Person = { name: str; age: i64 }

let people = [{ name = "Alice"; age = 30 }; { name = "Bob"; age = 12 }]

println (people |> filter (_.age >= 18) |> map _.name)
# => ["Alice"]

let square: f64 -> f64 = _ * _

println (square 3.0)
# => 9.0
```

- In `_ + 1`, the `_` stands for the parameter, so it means `fun x -> x + 1`. `_.name` reads a field.
- Every `_` of one such function is the same parameter: `_ * _` is a square, and not a function with two parameters.
- The function reaches to the nearest parentheses or argument around the `_`. So `filter (_.age >= 18)` needs
  parentheses, and `map _.name` does not.

## Recursion

<!-- tests/docs/recursion.endo -->
<!-- endo-no-check -->
```endo
uses console

let rec sumTo (n: bigint): bigint = if n <= 0 then 0 else n + sumTo (n - 1)

println (sumTo 10)
# => 55

let rec isEven (n: u8): bool = if n == 0 then true else isOdd (n - 1)
and isOdd (n: u8): bool = if n == 0 then false else isEven (n - 1)

println (isEven 10)
# => true
```

- A function that calls itself needs `let rec`. Without it, `endo check` proposes that.
- Functions that call each other are joined with `and`.
- `let rec` is only for functions, not for other values.

A call that is not finished takes space on the stack. `sumTo` still has to add when the inner call returns, so it
works for some thousand steps only: in a trial for 5,000, but no more for 10,000. Then the program stops with
`out of stack`, and [no cleanup runs](error-handling.md#when-a-program-stops). If the call is the last thing that
the function does, as in `isEven`, there is no such limit. A call inside of `try`, in a block with `let use`, or
with a `?` behind it is not the last thing. For a sum, pass the total on as a parameter:

<!-- endo-no-check -->
```endo
uses console

let rec sumTo (total: bigint) (n: bigint): bigint = if n <= 0 then total else sumTo (total + n) (n - 1)

println (sumTo 0 100000)
# => 5000050000
```

A recursive function has to [end](effects.md#what-ends): it passes on only a part of what it got, or something gets
smaller each time. Otherwise it says `uses diverge`.

## Any Number of Arguments

`...name` as the last parameter takes all further arguments as a list:

<!-- endo-no-check -->
```endo
uses console

let joined (separator: str) ...words = join separator words

println (joined ", " "a" "b" "c")
# => a, b, c

println $"[{joined ", "}]"
# => []
```

- A call with only the arguments in front gives an empty list for the rest, and no function.
- If `...name` is the only parameter, `f ()` calls the function with an empty list.
- With fewer than the arguments in front, it gives a function, like any other call.
- A list cannot be spread over the arguments of a function. `...list` exists only in a
  [command](command-execution.md#arguments).

## Behind a Dot

<!-- tests/docs/dot_calls.endo -->
<!-- endo-no-check -->
```endo
uses console

let shout (text: str): str = text + "!"

let word = "hey"

println (word.shout, " a ".trim, [1; 2; 3].length)
# => ("hey!", "a", 3)
```

`x.f` is `f x`, if the type of `x` is known and has no field of that name. It works for functions of the file and
built-in ones whose first parameter fits. `map` and `filter` take the list last, so they are written with `|>`.
