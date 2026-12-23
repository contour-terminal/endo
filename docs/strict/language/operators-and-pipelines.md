---
title: Operators and Pipelines
description: Arithmetic, comparison and logic, the pipe, and which operator comes first.
---

# Operators and Pipelines

## Overview

| Operator | Meaning | For |
|---|---|---|
| `+` `-` `*` `/` `%` | arithmetic | two numbers of the same type; [sizes and times](type-system.md#sizes-and-times) |
| `**` | power | two numbers of the same type |
| `-x` | the opposite | numbers |
| `+` | joins | two texts |
| `==`, `<>` or `!=` | same contents, different contents | all types [that can be compared](type-system.md#comparison) |
| `<` `<=` `>` `>=` | order | numbers, texts, sizes, times |
| `&&`, `\|\|`, `!` | and, or, not | `bool` |
| `::` | puts an element in front | an element and a list |
| `@` | joins | two lists |
| `\|>` | passes a value to a function | a value and a function |
| `>>`, `<<` | [joins functions](functions.md#functions-as-values) | two functions |
| `?\|` | [a value for `None` and `Error`](error-handling.md#missing-values) | an `option` or `result`, and a value |
| `<-` | [changes](variables-and-bindings.md#names-that-change) | a `let mut`, a `ref` or a property |

- `&&` and `||` look at their right side only if the left one does not decide.
- `not` is a function that does the same as `!`. So `not isEmpty xs` is an error, and `!isEmpty xs` or
  `not (isEmpty xs)` is right.
- For bits, there are the functions `shiftLeft` and `shiftRight`. `<<` and `>>` are no shifts, and there are no
  operators for "and" and "or" of bits.
- `=` only defines names. To compare, write `==`.
- There is no `+=`, no `<|`, and no `"=" * 40`; use `repeat 40 "="`.

## Which Operator Comes First

From the strongest to the weakest:

| | Operators | Several in a row |
|---|---|---|
| 1 | a call `f x`, `x.name`, `xs[i]`, `x?` | from the left |
| 2 | `-x`, `!x` | |
| 3 | `**` | from the right: `2 ** 3 ** 2` is `2 ** 9` |
| 4 | `*` `/` `%` | from the left |
| 5 | `+` `-` | from the left |
| 6 | `..` | |
| 7 | `@` | from the left |
| 8 | `::` | from the right |
| 9 | `==` `<>` `<` `<=` `>` `>=` | see below |
| 10 | `&&` | from the left |
| 11 | `\|\|` | from the left |
| 12 | `>>` `<<` | from the left |
| 13 | `\|>` | from the left |
| 14 | `<-` | |

<!-- tests-strict/docs/precedence.endo -->
<!-- endo-no-check -->
```endo
uses console

println (1 + 2 * 3 ** 2, (1 + 2) * 3)
# => (19, 9)

println (2 ** 3 ** 2, 10 - 3 - 2)
# => (512, 5)

println (1 + 1 == 2 && 3 > 2 || false)
# => true

println (0 :: [1] @ [2] == [0; 1; 2])
# => true

let missing: option<i64> = None

println (missing ?| 4 + 10, (missing ?| 4) + 10)
# => (14, 14)

println (Some 1 ?| 4 + 10, (Some 1 ?| 4) + 10)
# => (1, 11)
```

- **`?|`** takes the single value on its left, and everything on its right. So `missing ?| 4 + 10` is
  `missing ?| (4 + 10)`. Behind a pipe it needs parentheses: `(name |> env) ?| "none"`.
- **A sign in front of a power** is an error, because readers disagree about `-2 ** 2`. Write `(-2) ** 2` or
  `-(2 ** 2)`.
- **Behind `|>`**, a comparison or a sum belongs to the function: `xs |> length == 2` is an error. Write
  `length xs == 2`.
- **Comparisons cannot be chained**: `1 < x < 5` is an error. Write `1 < x && x < 5`.
- **Minus** with spaces on both sides is always a minus. `n-1` is `n - 1` too, but `a-b` is a
  [name](lexical-elements.md#names), and `n -1` a call of `n` with `-1`. Both are errors if they are not meant.

## The Pipe `|>`

<!-- tests-strict/docs/pipelines.endo -->
<!-- endo-no-check -->
```endo
uses console

let words = " the quick brown fox " |> trim |> split " "

words
    |> filter (fun word -> byte_length word > 3)
    |> map toUpper
    |> join "-"
    |> println
# => QUICK-BROWN

println (words |> length |> (_ * 2))
# => 8
```

- `x |> f` is `f x`. If the function has other arguments, the value becomes the last one: `text |> split " "` is
  `split " " text`.
- The value on the left is computed first.
- In several lines, each line starts with `|>` and is indented.
- A step can be any function: a name, one with some arguments, `fun x -> …`, or a
  [placeholder](functions.md#placeholders) in parentheses such as `(_ * 2)`.

## `|>` and `|`

| | Connects | Passes |
|---|---|---|
| `\|` | the stages of a [command](command-execution.md#pipelines) | text |
| `\|>` | functions | a value of any type |

Both go together. A command in parentheses gives a `result` with its output, and `?` takes the text out:

<!-- endo-no-check -->
```endo
uses console

let sizes = (& echo "3 10 7" | (split " "))? |> map (fun text -> parseI64 text ?| 0)

println (sizes |> sort)
# => [3; 7; 10]
```

## Long Lines

An expression goes on in the next line if that line is indented more than the statement, or if parentheses are still
open. An operator can stand at the end of a line or at the start of the next one. `|>`, `&&` and `||` continue the
line above also if they stand in the column of the statement.
