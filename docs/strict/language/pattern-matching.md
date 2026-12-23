---
title: Pattern Matching
description: The match expression and its patterns.
---

# Pattern Matching

`match` compares a value with patterns, from top to bottom, and takes the first arm that fits.

<!-- tests-strict/docs/patterns.endo -->
<!-- endo-no-check -->
```endo
uses console

type Shape =
    | Circle of radius: f64
    | Rect of width: f64 * height: f64
    | Dot

let describe (shape: Shape): str =
    match shape with
    | Circle radius when radius > 10.0 -> "a large circle"
    | Circle _ -> "a circle"
    | Rect (width, height) as whole -> $"{whole} with the area {width * height}"
    | Dot -> "a dot"

println (describe (Circle 20.0))
# => a large circle

println (describe (Rect (2.0, 3.0)))
# => Rect (2.0, 3.0) with the area 6.0

let size (n: i64): str =
    match n with
    | 0 -> "none"
    | 1 | 2 | 3 -> "a few"
    | _ -> "many"

println (size 0, size 2, size 50)
# => ("none", "a few", "many")
```

## Every Value Needs an Arm

- If a value fits no arm, `endo check` reports it, with an example of what is missing and a proposal:
  `not every value has an arm, missing: Triangle _`. The [start page](index.md#an-error) shows such an error.
- An arm with a condition (`when`) does not count for this, because the condition can be false.
- For numbers and texts, a last arm `| _ -> …` or `| other -> …` is needed.
- An arm that can never be reached is a warning.
- All arms give the same type.

When a case is added to a union, every `match` that forgets it becomes an error. An arm `| _ -> …` gives that up.

## Patterns

| Pattern | Fits | Names |
|---|---|---|
| `_` | everything | |
| `name` | everything | the value |
| `1`, `-1`, `2.5`, `"a"`, `true` | this value | |
| `Dot`, `Circle radius`, `Rect (w, h)` | a case of a union | its fields |
| `Some x`, `None`, `Ok x`, `Error e` | an `option` or a `result` | what is inside |
| `(a, b)` | a tuple | its parts |
| `[]`, `[a]`, `[a; b]` | a list with exactly this many elements | the elements |
| `first :: rest` | a list with at least one element | the first element, and the list of all others |
| `{ name; age = 30; _ }` | a record | `name`; the other fields named must fit their pattern |
| `p \| q` | what fits one of the two | both sides must give the same names, of the same types |
| `p as whole` | what fits `p` | also the whole value |
| `p when condition` | what fits `p` if the condition holds | |

- Patterns can stand inside of others.
- A record pattern names all fields, or ends with `_` for the rest.
- A word with a capital letter is always a case. A misspelt one is an error, and never a new name.
- There are no patterns for ranges such as `1..5`. Use a condition: `n when n >= 1 && n <= 5`.
- There is no short form `function | …`. Write `fun x -> match x with …`.

<!-- tests-strict/docs/patterns_inside.endo -->
<!-- endo-no-check -->
```endo
uses console

type User = { name: str; age: option<i64> }

let show (xs: list<str>): str =
    match xs with
    | [] -> "nobody"
    | [name] -> name
    | [a; b] -> $"{a} and {b}"
    | first :: rest -> $"{first} and {length rest} more"

println (show ["Ann"; "Bob"], show ["Ann"; "Bob"; "Cid"])
# => ("Ann and Bob", "Ann and 2 more")

let describe (user: User): str =
    match user with
    | { name = "root"; _ } -> "the administrator"
    | { name; age = Some age } -> $"{name}, {age}"
    | { name; age = None } -> name

println (describe { name = "Ann"; age = Some 30 })
# => Ann, 30

match (parseI64 "4", parseI64 "x") with
| (Ok a, Ok b) -> println (a + b)
| (Error message, _) | (_, Error message) -> println message
# => not a whole number
```

## Where Else Patterns Stand

`let`, parameters, `fun` and `for` take patterns as well, but only those that fit every value. See [Taking values
apart](variables-and-bindings.md#taking-values-apart).

`try … with` has arms like a `match`, see [Error handling](error-handling.md#handling-an-error).
