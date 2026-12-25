---
title: Error Handling
description: Options, results, the operators ? and ?|, try, own types for errors, and when a program stops.
---

# Error Handling

A function that can fail says so in its type, and its caller has to do something about it. There are no exceptions.

| Type | Values | For |
|---|---|---|
| `option<'a>` | `Some x`, `None` | something may be missing, and that needs no explanation |
| `result<'a, 'e>` | `Ok x`, `Error e` | something may fail, and `e` says why |

[Options and results](type-system.md#options-and-results) shows both types with a first example.

A `result` that nobody looks at is an error of `endo check`. There are four ways to look at one: `match`, `?`, `?|`
and `try`. `ignore (f x)` drops one on purpose. A few ways to lose one are
[not noticed](variables-and-bindings.md#values-that-are-not-needed).

## Passing an Error On

<!-- tests/docs/passing_errors_on.endo -->
<!-- endo-no-check -->
```endo
uses console

let readAll (texts: list<str>): result<list<i64>, str> =
    let mut numbers = []
    for text in texts do
        numbers <- numbers @ [(parseI64 text)?]
    Ok numbers

println (readAll ["1"; "2"])
# => Ok [1; 2]

println (readAll ["1"; "two"; "3"])
# => Error "not a whole number"
```

`x?` takes the value out of an `Ok` or `Some`. For an `Error` or `None`, the function ends at this point and gives
it back.

- The function must give a `result` with the same type of error, or for an `option` an `option`. To go from one to
  the other, use `match`.
- The last value of the function is not wrapped by itself: write `Ok total`.
- At the top level of a script, `?` ends the script. It prints the error, nothing for a `None`, and the exit code is
  1, or the `code` of a built-in `Error`. In a module, `?` is not allowed at the top level.

- In `fun x -> …`, a `?` ends only this `fun`. So `map (fun text -> Ok (parseI64 text)?) texts` gives a list of
  results. To end the function around it, use a [comprehension](lists-and-collections.md#comprehensions).

## Missing Values

<!-- tests/docs/chaining_options.endo -->
<!-- endo-no-check -->
```endo
uses console

type Person = { name: str; nickname: option<str> }

let person: option<Person> = Some { name = "Alice"; nickname = None }

println (person?.name, person?.nickname)
# => (Some "Alice", None)

println (person?.nickname ?| "no nickname")
# => no nickname

println (Some 20 |> Option.map toText |> Option.defaultValue "none")
# => 20

println (parseI64 "x" ?| 0, person.isSome)
# => (0, true)
```

- `x ?| y` gives the value of `x`, or `y` for `None` and `Error`.
- `x?.field` reads a field of an `option` of a record, and gives an `option`. If the field is an `option` itself,
  the two are joined to one.
- `Option.map`, `Option.bind` and `Option.defaultValue` work with `|>`. There are no such functions for `result`.

## Handling an Error

<!-- tests/docs/try_with.endo -->
<!-- endo-no-check -->
```endo
uses console

let numberOr (fallback: i64) (text: str): i64 =
    try parseI64 text with
    | Error _ -> fallback

println (numberOr 0 "42", numberOr 0 "x")
# => (42, 0)

let read (text: str): result<i64, str> =
    try
        println $"reading {text}"
        parseI64 text
    finally
        println "done"

println (read "7")
# => reading 7
# => done
# => Ok 7
```

`try … with` looks at the value of its body:

- If the body gives a `result` or `option`, the `try` gives what is inside of `Ok` or `Some`, and passes an `Error`
  or `None` to the arms. If the body has a `?` or a command on a line of its own in it, it makes no difference
  whether it ends with `n` or `Ok n`.
- A `?` in the body leads to the arms, and does not end the function. The same holds for a
  [command](command-execution.md#failure) that fails on a line of its own.
- If nothing in the body can fail, that is an error.

`try … finally` runs its last part also after an `Error`, a failed check, `exit` and Ctrl-C. It does not run it if
memory or stack runs out, or if the process is killed. It does not change the result. `with` and `finally` cannot
stand in one `try`; put one `try` into another.

## Own Errors

An error can be of any type. A text is enough if it is only shown. A union is better if the caller should tell the
reasons apart:

<!-- tests/docs/own_errors.endo -->
<!-- endo-no-check -->
```endo
uses console

type LoadError =
    | Missing of name: str
    | TooLarge of size: Size

let load (name: str): result<str, LoadError> =
    match name with
    | "big" -> Error (TooLarge 5MB)
    | "small" -> Ok "content"
    | _ -> Error (Missing name)

let report (name: str): unit =
    match load name with
    | Ok text -> println text
    | Error (Missing which) -> println $"there is no {which}"
    | Error (TooLarge size) -> println $"{size} is too much"

each report ["small"; "big"; "other"]
# => content
# => 5 MB is too much
# => there is no other
```

The built-in record `Error` is what commands fail with: `{ code: i64; message: str }`. A function can give one of
its own, and a script that ends with it gets its exit code:

<!-- endo-no-check -->
```endo
let port (text: str): result<i64, Error> =
    match parseI64 text with
    | Ok n when n > 0 -> Ok n
    | _ -> Error { code = 2; message = $"'{text}' is no port" }
```

## When a Program Stops

Some mistakes are no `Error`: a whole number that does not fit its type, a division of whole numbers by zero, an
index outside of a list, a negative exponent, shifting by too many bits, and a place marked `unreachable` that is
reached after all. The program then ends with a message and exit code 1:

```text
report.endo:12:9: check failed: division by zero
```

`try … with` cannot catch that. Everything that a `finally` or
[`let use`](memory-model.md#files-that-must-be-closed) has to do still runs. How to avoid such a stop is described
under [When a number does not fit](type-system.md#when-a-number-does-not-fit).

A recursion that is too deep also stops the program with exit code 1. The message is only `out of stack`, without a
line, and then no `finally` and no `let use` runs. See [Recursion](functions.md#recursion).

`unreachable` stands where an arm is needed, but the program can never get there:

<!-- endo-no-check -->
```endo
let firstWord (text: str): str =
    match split " " text with
    | word :: _ -> word
    | [] -> unreachable // a separator that is not empty gives at least one part
```

`endo check` counts such a place, and does not judge whether the comment is right.
