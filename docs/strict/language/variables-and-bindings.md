---
title: Variables and Bindings
description: Names for values, names that change, cells, destructuring, properties and environment variables.
---

# Variables and Bindings

## Names for Values

<!-- tests-strict/docs/bindings.endo -->
<!-- endo-no-check -->
```endo
uses console

let width = 3
let height: i64 = 4
let area =
    let factor = 2
    width * height * factor

println area
# => 24

let width = 10

println (width, let half = width / 2 in half + 1)
# => (10, 6)
```

- `let name = value` gives a value a name. The value cannot be changed afterwards.
- A type can be added: `let height: i64 = 4`.
- The value can be a block of its own in the next lines, indented. Names in it are not visible outside.
- `let x = a in b` puts a name and its use on one line.
- A later `let` with the same name is a new value, which hides the earlier one from there on. A
  [module](modules-and-imports.md#modules) must define each name of its top level only once.
- A name can be used only below its definition. In a function, the names of the whole file above it are visible.
- Words of the language, such as `if` or `match`, cannot be names.

## Names That Change

<!-- tests-strict/docs/mutable.endo -->
<!-- endo-no-check -->
```endo
uses console

let mut count = 0

for word in ["a"; "b"; "c"] do
    count <- count + 1

println count
# => 3

let total = ref 0

let add (n: i64): unit = total <- total.value + n

[1; 2; 3] |> each add

println total.value
# => 6
```

**`let mut`** defines a name whose value `<-` changes. The type stays the same.

- Without `mut`, `<-` is an error: `this cannot be changed`.
- A `let mut` inside of a function cannot be used by a function that is defined there, also not by `fun x -> …`. The
  error proposes a `ref`. In a loop, it can be used.
- A `let mut` at the top level can be used by the functions of the file.
- There is no `+=`.

**`ref`** makes a cell. `r.value` reads it. `r <- v` and `r.value <- v` write it.

- A cell can be passed on and stored. `let other = r` is the same cell, not a copy.
- A cell prints as `ref 6`.
- Two cells cannot be compared; compare their `value`.
- A `let mut` or `ref` at the top level cannot hold a function.

## Taking Values Apart

<!-- tests-strict/docs/destructuring.endo -->
<!-- endo-no-check -->
```endo
uses console

type Person = { name: str; age: i64 }

let (first, second) = ("a", 1)
let (_, third) = (true, 2.5)
let { name; age } = { name = "Alice"; age = 30 }

println (first, second, third, name, age)
# => ("a", 1, 2.5, "Alice", 30)
```

- Such a pattern must fit every value of the type. `let (Some x) = …` is an error, since `None` is possible. Use
  [`match`](pattern-matching.md).
- `_` stands for a part that is not needed. In a record, `_` stands for all fields that are not named:
  `let { name; _ } = person`.
- The type of the record must be declared.

## Values That Are Not Needed

A value that nothing uses is an error, so that a forgotten step is noticed. `ignore (f x)` drops it on purpose. For a
`result`, `let _ = …` is not enough.

A `result` inside of another value must be looked at too. After `let pair = (1, f x)`, a `let (a, _) = pair` alone is
an error, since nothing looks at the `result` in `pair`. The same holds for a `match` in which no arm looks at it, as in
`match f x with | _ -> 1`, and for `(f x, 1).1`.

`endo check` does not notice every `result` that is lost. These count as a look at it, although they are none:

- to read another field of a value with a name, as in `job.id`, or of what a function gives
- to pass it to a function that does not use it, as in `[f x] |> length`
- a pattern for the case, list or `option` around it: `| Some _ -> …`
- a pattern of a `for`, or of a parameter, that leaves it out

A name that nothing uses is a warning: `'total' is never used`. This holds for names inside of functions, for
`private` definitions, and for values at the top level of a script. Parameters, functions of a script, `let use` and
`let export` are not reported, nor is a name that starts with `_`, such as `_total`. If the file has errors, these
warnings are left out.

## Properties

A property looks like a name, and runs a function each time it is read or written.

<!-- tests-strict/docs/property.endo -->
<!-- endo-no-check -->
```endo
uses console

let mut private celsius = 20.0

let fahrenheit
    with get () = celsius * 1.8 + 32.0
    and set value = celsius <- (value - 32.0) / 1.8

println fahrenheit
# => 68.0

fahrenheit <- 212.0

println celsius
# => 100.0
```

- `with get () = …` alone makes a property that cannot be written.
- The parameter of `set` can have a type: `and set (value: f64) = …`.
- Properties stand at the top level of a file or in a module, where they are read as `Settings.width`.

## Environment Variables

`let export NAME = value` defines a name and sets the environment variable for all programs that start later. The
value is a text, a truth value or a number. After `let export mut NAME = …`, each `NAME <- …` sets the variable
again. In a module, `let export` is an error.

<!-- endo-no-check -->
```endo
uses console, env

let export mut STAGE = "test"
STAGE <- "release"

println (env "STAGE")
# => Some "release"
```

`env "NAME"` reads any variable and gives an `option`, `None` if it is not set. `$NAME` does not exist in files.

`export NAME` and `let global` are gone, see [Which of today's features files
keep](modules-and-imports.md#which-of-todays-features-files-keep).
