---
title: The Endo Language
description: What the language of Endo is, and how a program in it looks.
---

# The Endo Language

The language of Endo is statically typed, looks much like F#, and has commands as in a
shell. A script with a mistake in its names or types does not start at all, and neither does one that is not
[proven](../safety.md): a number that can get too large, an index that can be wrong or a contract that can be broken is an
error before it runs. A command that fails is noticed when the script runs. `init.endo` and the
other [session files](modules-and-imports.md#kinds-of-files), which the shell runs by itself, are meant to leave out
only the faulty statements.

## A First Program

<!-- tests/docs/average.endo -->
<!-- endo-no-check -->
```endo
uses console

let average (xs: list<i64>): option<i64> =
    match xs with
    | [] -> None
    | _ ->
        match checkedSum xs with
        | Some total -> Some (total / length xs)
        | None -> None

println (average [10; 20; 60])
# => Some 30

println (average [])
# => None
```

- `uses console` says what the program does outside of itself: it writes to the terminal.
- `average` takes a list of whole numbers and gives an `option`: `Some` with the average, or `None`.
- `checkedSum` gives `None` if the sum does not fit in an `i64`.
- `match` looks at each possible form of a value. Each line `| pattern -> value` of it is called an arm.
- A line with `# =>` is a comment. On these pages it shows what the line above it prints.

`endo check average.endo` says:

```text
ok: 1 file, no errors
not verified: 2 places still need a proof
```

The first line means that names and types are right. The second one counts what only a proof can tell, such as that the
division cannot go wrong. `endo check --prove` proves these two, and so does `endo average.endo` before it runs the
script. [Checking files](check.md) explains each line.

## An Error

This program forgets a case:

<!-- tests/docs/missing_case.endo -->
<!-- endo-no-check -->
```endo
uses console

type Shape =
    | Circle of radius: f64
    | Square of side: f64
    | Triangle of base: f64 * height: f64

let area (shape: Shape): f64 =
    match shape with
    | Circle radius -> 3.14159 * radius * radius
    | Square side -> side * side

println (area (Square 2.0))
```

`endo check` rejects it with exit status 1:

```text
error: not every value has an arm, missing: Triangle _
  --> missing_case.endo:9:11
  |     match shape with
              ^^^^^
  fix: write an arm for it: | Triangle _ -> …
```

An error names the file, the line and the column, and shows the place. Most errors also have a line `fix:` with a
proposal.

## What Is Checked

| | By `endo check` |
|---|---|
| names, types, sizes of numbers | checked; a mistake is an error |
| a `match` covers every case | checked; a missing case is an error |
| a `result` is not ignored | checked; an ignored one is an error |
| whole numbers stay in range, no division by zero, `xs[i]` exists | counted, and proven with `--prove` |
| [effects](effects.md): a file says what it does | checked; a missing one is an error |
| loops and recursion end | checked, or the program says `uses diverge`. If only a number shows it, the place is listed, since that needs a proof |
| `requires`, `ensures`, `where` and other [contracts](contracts.md) | their types and effects are checked, and the conditions proven with `--prove` |

`endo FILE` asks for all of it, the [proofs](contracts.md#running-only-what-is-proven) included, before it runs the file.
With the line `without proof` in the file, and at the prompt, these places are tested while the program runs instead, and
a wrong one stops it with a message.

## The Prompt

These pages are about files. The prompt has the same types and the same names for numbers, but commands need
no `&` there, and nobody has to write `uses`. The [shell overview](../shell/index.md) shows both side by side.

## For Readers Who Know F#

These things look like F#, and are different:

- The types are `i64`, `f64` and `str`, not `int`, `float` and `string`. A name that can change is `let mut`.
- `'a'` is a text, like `"a"`. There is no type for a single character.
- The functions for lists have no module in front: `map`, not `List.map`. There is no `printfn`; use `println` with
  `$"…{value}…"`.
- An operator is no function: write `fun a b -> a + b`, not `(+)`. For one parameter, there is the
  [placeholder](functions.md#placeholders): `(_ + 1)`.
- `[1, 2]` is a list of two numbers, not of one pair.
- In a list, a line break does not take the place of a `;`.
- `x?` and `x ?| y` take the place of `let!` and of exceptions, see [Error handling](error-handling.md).

## Pages

- [Variables and bindings](variables-and-bindings.md): `let`, `let mut`, `ref`, properties
- [Functions](functions.md): definitions, functions as values, placeholders, recursion
- [Types](type-system.md): numbers, texts, records, unions, options and results, conditions
- [Pattern matching](pattern-matching.md): `match` and all patterns
- [Error handling](error-handling.md): `?`, `?|`, `try`, own errors, and when a program stops
- [Control flow](control-flow.md): `if`, `for`, `while`
- [Operators and pipelines](operators-and-pipelines.md): all operators, which one comes first, and `|>`
- [Lists and collections](lists-and-collections.md): lists, ranges, comprehensions, tuples
- [Lazy evaluation](lazy-evaluation.md): `lazy` and `seq`
- [Memory and open files](memory-model.md): what can change, `let use`, `let manual`
- [Commands in files](command-execution.md): programs, pipelines, file name patterns, redirects, exit codes
- [Files and modules](modules-and-imports.md): kinds of files, imports, and which features of the old language files keep
- [Standard library](standard-library.md): the built-in functions
- [Lexical elements](lexical-elements.md): lines, comments, names, reserved words, literals
- [Grammar](grammar.md): the syntax in a formal notation
- [Checking files](check.md): `endo check`, its options and its output
- [What Endo promises](trust.md): what is checked, what is only trusted, and the known holes

[Moving to the new language](../migration.md) lists what changes from the old language.
