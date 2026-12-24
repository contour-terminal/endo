---
title: Types
description: Numbers, texts, sizes, times, records, unions, options, results and conditions.
---

# Types

Every expression has a type that is known before the program runs. Types are mostly found by themselves; they have
to be written for the [exported functions of a module](modules-and-imports.md#modules), and where nothing else tells
the type.

## Overview

| Type | Values |
|---|---|
| `i8` `i16` `i32` `i64` | whole numbers with a sign |
| `u8` `u16` `u32` `u64` | whole numbers from 0 |
| `bigint` | whole numbers without a limit |
| `f32` `f64` | floating point numbers |
| `bool` | `true`, `false` |
| `str` | texts, always valid Unicode |
| `unit` | only `()`, for "nothing to say" |
| `list<i64>` | `[1; 2; 3]` |
| `(i64, str)` | tuples: `(1, "a")` |
| `option<i64>` | `Some 1`, `None` |
| `result<i64, str>` | `Ok 1`, `Error "why"` |
| `i64 -> str` | functions |
| `ref<i64>` | a cell whose value can change |
| `Size`, `TimeSpan`, `DateTime` | sizes in bytes, durations, points in time |

The names `int`, `float` and `string` do not exist. `endo check` names the replacement: `i64`, `f64`, `str`.

## Numbers

<!-- tests-strict/docs/numbers.endo -->
<!-- endo-no-check -->
```endo
uses console

let whole = 5
let fraction = 2.5
let byte: u8 = 200
let huge: bigint = 99999999999999999999

println (0xff, 0b1010, 0o17, 1e3)
# => (255, 10, 15, 1000.0)

println (byte + 5)
# => 205

println (7 / 2, -7 / 2, -7 % 2)
# => (3, -3, -1)

println (f64 whole + fraction)
# => 7.5

println (huge * huge)
# => 9999999999999999999800000000000000000001

println (1.0 / 0.0, 0.1 + 0.2)
# => (inf, 0.30000000000000004)
```

- A whole number in the source is an `i64` and one with a point or exponent an `f64`, unless the place expects
  another type, as in `let byte: u8 = 200` or `byte + 5`.
- One that does not fit its type is an error: `300 does not fit in u8`. But in `u8 300`, the number is an `i64` that
  is converted: that stops the program when it runs.
- Only the statement itself counts, not what follows. After `let x = 5`, `x` is an `i64`.
- `/` on whole numbers rounds toward zero, and `%` has the sign of its left side.
- `**` is the power: `2 ** 10`.
- An operator whose operands have no known type uses `i64`, as in `let add x y = x + y`.

### When a Number Does Not Fit

Arithmetic on whole numbers of a fixed size can leave their range. `endo check` does not find that yet; it only
counts the places. When the program runs, it stops at such a place:

<!-- endo-no-check -->
```endo
uses console

let byte: u8 = 200

println (byte + 100)
```

```text
bytes.endo:5:10: check failed: the result does not fit its type
```

The same holds for a division of whole numbers by zero, for a negative exponent, for shifting by too many bits, and
for [`xs[i]`](#lists-and-tuples) outside of the list. Such a stop is not an `Error` that the program could handle.

Arithmetic on floating point numbers never stops the program. The result becomes `inf` (infinite) or `nan` (not a
number): `1e308 * 10.0` is `inf`, and `0.0 / 0.0` is `nan`.

There are three ways to avoid it. `bigint` has no limits. A test in front, such as `if n > 0`, rules the case out.
Or a function says what is meant, as in the next section.

### Conversions

Numbers of different types do not mix. `whole + 0.5` with an `i64` is an error,
`the two sides have different types: i64 and f64`. Conversions are written out:

<!-- tests-strict/docs/conversions.endo -->
<!-- endo-no-check -->
```endo
uses console

let big: i64 = 300
let small: u8 = 200

println (i64 small, f64 small, bigint small)
# => (200, 200.0, 200)

println (tryU8 big, tryU8 small, tryI64 2.9)
# => (None, Some 200, Some 2)

println (checkedAdd small 100, wrappingAdd small 100, saturatingAdd small 100)
# => (None, 44, 255)

println (checkedDiv big 0)
# => None

println (parseI64 "42", parseI64 "4x")
# => (Ok 42, Error "not a whole number")

println (toText big + "!")
# => 300!
```

| Form | Meaning |
|---|---|
| `i64 x`, `u8 x`, `f64 x`, `bigint x`, … | converts. If the value may not fit, the running program tests it, and stops if it does not |
| `tryU8 x`, `tryI64 x`, `tryBigint x`, … | `Some` with the number, or `None` if it does not fit |
| `checkedAdd`, `checkedSub`, `checkedMul`, `checkedDiv`, `checkedMod`, `checkedNeg`, `checkedPow`, `checkedSum` | `None` if the result does not fit; `checkedDiv` and `checkedMod` also for a division by zero, `checkedPow` for a negative exponent |
| `wrappingAdd` and so on | keeps only the bits that fit. There is no `wrappingMod` |
| `saturatingAdd` and so on | the nearest number that fits. There is no `saturatingMod` |
| `parseI64`, `parseF64` | reads a text, as a `result` |
| `toText` | any value as a text, as `println` shows it |

The `wrapping…` and `saturating…` functions still stop the program at a division by zero and a negative exponent.
Only the `checked…` functions give `None` there.

From a floating point number to a whole one, the fraction is dropped. From a large whole number to a floating point
one, the value is rounded.

## Comparison

<!-- tests-strict/docs/comparison.endo -->
<!-- endo-no-check -->
```endo
uses console

println (1 == 1, 1 <> 2, "a" < "b", "Z" < "a")
# => (true, true, true, true)

println ([1; 2] == [1; 2], Some 1 == None, (1, "a") == (1, "a"))
# => (true, false, true)

println (2KB > 1500B, 90s == 1min + 30s)
# => (true, true)
```

- `==` and `<>` (or `!=`) compare contents. Both sides must have the same type. Functions, `ref`, `lazy` and `seq`
  cannot be compared, nor anything that contains one.
- `<`, `<=`, `>` and `>=` work on numbers, `str`, `Size`, `TimeSpan` and `DateTime`, and on nothing else. Texts are
  ordered by their bytes in UTF-8, so `"Z" < "a"`.
- `nan` equals nothing, not even itself, also inside of a list or record. `sort` puts it last.
- Floating point numbers are rounded, so `0.1 + 0.2 == 0.3` is false.
- A generic function that compares its parameters can only be called with types that can be compared.

## Texts

<!-- endo-no-check -->
```endo
uses console

let name = "World"

println $"Hello, {name}! {1 + 2}"
# => Hello, World! 3

println 'as written: {name} $x'
# => as written: {name} $x
```

- `"…"` knows the escapes `\"`, `\\`, `\n`, `\t`, `\r`, `\$` and `\u{e9}`. An unknown one such as `\d` is an error;
  write `\\d`.
- `$"…{expression}…"` puts values into a text.
- `"Hello, $name"` is an error rather than the text or the value, since either could be meant. Write
  `$"Hello, {name}"`, or `\$` for a dollar sign.
- `byte_length`, `codepoint_length` and `grapheme_length` give the length of a text. `length` is for lists.

## Sizes and Times

<!-- tests-strict/docs/sizes_and_times.endo -->
<!-- endo-no-check -->
```endo
uses console

let limit = 10MB
let pause = 1min + 30s

println (limit, limit.bytes)
# => (10 MB, 10485760)

println (pause, pause.milliseconds)
# => (1m 30s, 90000)

println (1536B, 10KB * 2, 10KB / 4, 1.5h)
# => (1.5 KB, 20 KB, 2.5 KB, 1h 30m)

println (Size.fromKB 3, TimeSpan.fromSeconds 5)
# => (3 KB, 5s)
```

- The units are `B`, `KB`, `MB`, `GB` and `TB` for sizes, in steps of 1024, and `ms`, `s`, `min` and `h` for times.
- Two values of the same type can be added and subtracted, and each can be multiplied with an `i64` or divided by
  one. For anything else use the number inside: `bytes` or `milliseconds`.
- A size prints in the largest unit that it reaches, with one digit behind the point, cut off.
- `DateTime` values come from functions such as `DateTime.now ()` and `DateTime.fromEpoch`, and cannot be built by
  hand.

## Lists and Tuples

All elements of a list have one type; a tuple has a fixed number of parts, each with its own.

<!-- endo-no-check -->
```endo
uses console

let xs = [10; 20; 30]

println (xs[1], length xs, 0 :: xs)
# => (20, 3, [0; 10; 20; 30])

println ([1..4], xs |> filter (_ > 10) |> map (_ / 10))
# => ([1; 2; 3; 4], [2; 3])

let (name, age) = ("Alice", 30)

println (age, name)
# => (30, "Alice")
```

- `xs[i]` is written without a space and counts from 0. `f [i]` passes a list to `f`. An index outside of the list
  stops the program. `nth i xs` gives an `option` instead.
- Finding the element takes time in proportion to `i`.
- An empty list whose element type nothing tells is an error, as in `println []`. An annotation helps:
  `let none: list<i64> = []`.

## Records

<!-- tests-strict/docs/records.endo -->
<!-- endo-no-check -->
```endo
uses console

type Person = { name: str; age: i64 }

let alice = { name = "Alice"; age = 30 }
let older = { alice with age = 31 }

println older
# => { name = "Alice"; age = 31 }

println (alice.name, alice == older)
# => ("Alice", false)

let describe (person: Person): str = $"{person.name} is {person.age}"

println (describe alice)
# => Alice is 30
```

- All fields must be given. `{ alice with age = 31 }` copies the others.
- `{ name = …; age = … }` finds its type by the names of the fields.
- If the type of a value is open and exactly one record type has the field, as in `let f v = v.age`, that type is
  taken. If several have it, an annotation is needed.

## Unions

<!-- tests-strict/docs/unions.endo -->
<!-- endo-no-check -->
```endo
uses console

type Pet =
    | Dog of name: str
    | Cat of name: str * lives: i64

let describe (pet: Pet): str =
    match pet with
    | Dog name -> $"{name} barks"
    | Cat (name, lives) -> $"{name} has {lives} lives"

let tom = Cat ("Tom", 9)

println tom
# => Cat ("Tom", 9)

println (describe tom)
# => Tom has 9 lives

println tom.name
# => Tom
```

- The `|` in front of the first case can be left out: `type Color = Red | Green`. A union with a single case that holds
  nothing needs it.
- A field can be read with a dot only if every case has it. Otherwise `endo check` asks for a `match`.
- A `match` needs an arm for every case. `| _ -> …` takes the rest.

## Options and Results

`option<'a>` stands for a value that may be missing, `result<'a, 'e>` for an operation that may fail. There is no
null, and a function that can fail says so in its type.

<!-- tests-strict/docs/options_and_results.endo -->
<!-- endo-no-check -->
```endo
uses console

let half (n: i64): option<i64> =
    if n % 2 == 0 then Some (n / 2) else None

let quarter (n: i64): option<i64> =
    let h = (half n)?
    half h

println (quarter 12, quarter 10)
# => (Some 3, None)

println (quarter 10 ?| 0)
# => 0

let positive (text: str): result<i64, str> =
    let n = (parseI64 text)?
    if n > 0 then Ok n else Error "not positive"

println (positive "5", positive "-5", positive "x")
# => (Ok 5, Error "not positive", Error "not a whole number")

match positive "7" with
| Ok n -> println $"read {n}"
| Error message -> println $"failed: {message}"
# => read 7
```

- `x?` takes the value out of `Some` or `Ok`. For `None` or `Error`, the function ends there and gives that back. So
  the function must itself give an `option` or a `result`, with the same type of error.
- `x ?| y` is the value of `x`, or `y` if there is none.
- A `result` that is not looked at is an error, also behind `let _ =`. `ignore (f x)` drops one on purpose.
- An `option` or `result` whose type stays partly open needs an annotation: `let r: result<i64, str> = Ok 5`.

Commands and some functions fail with the built-in record `Error`, which has the fields `code` and `message`. See
[Commands in files](command-execution.md#failure).

## Type Parameters

<!-- tests-strict/docs/type_parameters.endo -->
<!-- endo-no-check -->
```endo
uses console

type Pair<'a, 'b> = { first: 'a; second: 'b }

let swap (pair: Pair<'a, 'b>): Pair<'b, 'a> =
    { first = pair.second; second = pair.first }

println (swap { first = 1; second = "one" })
# => { first = "one"; second = 1 }

let twice f x = f (f x)

println (twice (fun s -> s + "!") "hey", twice (_ * 2) 5)
# => ("hey!!", 20)
```

- `'a` stands for any type. Every use of `'a` in a signature is the same type.
- A function without annotations works for any type by itself if nothing in it asks for a certain one, like `twice`.
- Only functions and literals such as `[]` and `None` become generic. `ref []` holds elements of one type, which
  must be written if nothing tells it.

## Types with a Condition

`T where condition` is a type with fewer values. `self` is the value.

<!-- tests-strict/docs/conditions.endo -->
<!-- endo-no-check -->
```endo
uses console

type Port = i64 where self >= 1 && self <= 65535

let isPrivileged (port: Port): bool = port < 1024

let average (xs: list<i64> where xs != []): i64 = sum xs / length xs

println (isPrivileged (Port 80), average [10; 20; 60])
# => (true, 30)
```

!!! warning "Conditions are read, but not checked"

    `endo check` looks only at the names in a condition: an unknown one is an error. It does not look at types and
    fields, so `i64 where self > "a"` is not reported. It lists the condition as `not checked yet`, and does not
    prove it, nor does a running program test it yet. So a program with any type with a condition, or with another
    contract, cannot run before contracts are checked. For a `Port`, neither way to get one works until then: a
    program with `Port n` is refused, and one with `tryPort n` cannot be translated. This sample is the only one on
    this page that was not run.

- `type Port = i64 where …` is a type of its own. A `Port` can be used as an `i64`. The other way needs `Port n`.
- `tryPort n` will give an `option`. For now, `endo check` lists it as `not supported yet`.
- A condition directly on a parameter makes no new type: `average [1; 2]` passes an ordinary list.
- `type Name = str` without a condition is an error; there are no plain aliases.
- `requires` and `ensures` between the signature and the `=` of a function say the same about its parameters and its
  `result`. `decreases`, `invariant`, `assert` and `assume … because "…"` are read as well. All of them are in the
  same state.
- A condition on a whole record names its fields through `self`, as in `where self.low <= self.high`.
