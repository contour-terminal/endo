---
title: Checking Files
description: The command endo check, its options, its output and its exit status.
---

# Checking Files

`endo check` checks files of Endo without running them. It changes no file, except with `--fix`,
and writes files only with `--signatures`.

```bash
endo check build.endo            # one file
endo check build.endo tools      # a file, and every .endo file in a folder and below
endo check --json tools          # one JSON object for other programs
endo check --fix tools           # corrects the `uses` of the files, then checks them
endo check --signatures tools    # writes what each module offers into a file beside it
```

In a folder, hidden folders and those named `build` or `node_modules` are left out. A link in it that
leads to a file or folder outside is passed over and named; to check such a file, name the link itself. Modules that a
file imports are checked too.

## Options

| Option | Meaning |
|---|---|
| `--module-path=DIR` | looks for modules in this folder too. Can be given several times |
| `--fix` | writes what corrects a missing or wrong `uses` into the files, see [below](#correcting-files) |
| `--signatures` | writes for each module `Tools.endo` a file `Tools.endoi` with what it offers, see [below](#signatures) |
| `--prove` | proves that no check can fail while the files run, see [below](#proving) |
| `--solver NAME` | with `--prove`: asks this solver, see [below](#proving) |
| `--json` | prints one JSON object with all results instead of text |
| `--tree` | prints the typed tree of one file, see [below](#the-typed-tree) |
| `-h`, `--help` | prints a short help |

Where modules are searched is described under [Modules](modules-and-imports.md#where-modules-are-searched).

## Output

For the sample `average.endo` of the [start page](index.md#a-first-program):

```text
ok: 1 file, no errors
not verified: 2 places still need a proof
```

With an error, the first line begins with `failed`, and the errors stand above it:

```text
error: the two sides have different types: i64 and f64
  --> area.endo:4:10
  | println (area + 0.5)
             ^^^^^^^^^^
  fix: convert one side, as in 'f64 n'
failed: 1 file, 1 error
not counted because of errors in 1 file: places to prove, kinds not supported yet, what waits for a proof, what may do anything, what may never finish
```

A line that would count nothing is left out. These lines can follow the first one:

| Line | Meaning |
|---|---|
| `not verified: 2 places still need a proof` | places where the running program could stop: a number that may not fit, a division by zero, an index, a negative exponent, shifting by too many bits, `unreachable`, a condition of a [contract](contracts.md). Without `--prove`, `endo check` does not judge whether they can go wrong. The program tests each of them when it runs |
| `waiting for a proof: 1 clause` | a `where` at a place where it is only read so far, see [Contracts](contracts.md#what-does-not-work-yet). Also [loops and recursive functions](effects.md#what-ends) that have something that seems to get smaller, but nothing has proven that they end. Each of these has a line with its place |
| `not supported yet: …` | names something that the checker cannot translate yet. The file has no errors because of it, but cannot be translated |
| `proven: 12 places cannot fail` | with `--prove`: places of the first kind for which there is a proof |
| `assumed: 1 'assume' is checked only when the program runs` | with `--prove`: an `assume` that nothing proves. What is proven can rest on it |
| `may do anything: 3 files use process` | files that start other programs, or declare that they may |
| `may never finish: 1 file uses diverge` | files with something that nothing shows to end, or that declare it |
| `manual resources: 1` | values bound with `let manual`, which nothing closes by itself |
| `not counted because of errors in …` | what is not known, since a file has errors |

`at least` stands in front of a number if a part of it is not known. Places in imported modules are counted too.

**`ok` does not mean that the program is proven to be right.** It means that no error was found among those that
`endo check` looks for: names, types outside of conditions, missing cases, ignored results, and [effects](effects.md) that a file does not declare. See [What Is
Checked](index.md#what-is-checked).

## Proving

`endo check --prove` looks for a proof that no check can fail, for any input. What it cannot prove is an error. For

```text
let share (total: i64) (people: i64): i64 = total / people
```

it prints

```text
error: this can give a number that does not fit, for example with total = -9223372036854775808, people = -1
  --> share.endo:1:45
  | let share (total: i64) (people: i64): i64 = total / people
                                                ^^^^^^^^^^^^^^
  fix: limit the numbers, compute with 'bigint', or use a function such as 'checkedAdd'
error: this can divide by zero, for example with people = 0
  --> share.endo:1:45
  | let share (total: i64) (people: i64): i64 = total / people
                                                ^^^^^^^^^^^^^^
  fix: look first whether the divisor is 0
failed: 1 file, 2 errors
not verified: 2 places still need a proof
```

What the function needs is a [contract](contracts.md): with `requires people > 0`, the function is proven, and each call
has to show that it gives a positive number.

- Behind it is the solver [Z3](https://github.com/Z3Prover/z3), which comes with endo; there is nothing to install. A
  question that takes it too long or too much memory counts as not proven.
- `--solver z3` runs it in another process of endo, and is what happens without the option: if Z3 crashes, only one proof
  is missing. `--solver z3-direct` runs it in the same process, for a system that allows no other one, or to debug it.
- An `assume` is not proven. The running program checks it, and what follows from it counts as proven.
- Of a function that is called, only its contract is known, not its body. Of a loop, only its `invariant` is known.
- If the `requires` of a function contradict each other, nobody can call it, and that is an error.
- **A proof can be missing although the program is right.** Then say more: an `invariant`, an `ensures`, or an `assert`
  on the way.
- Loops and recursion have to [end](effects.md#what-ends) too, unless the function says `uses diverge`. The proof finds
  simple reasons by itself: a parameter that gets smaller, two that come closer, or the two sides of the condition of a
  `while`. For all others, write a `decreases` with a number, or with several as `(a, b)`.
- Floating point numbers are proven with their rounding and with `inf`, as the program computes them. So `x + y` needs to
  know that not both can be infinite, for example with `requires x < 1e300 && x > -1e300`. Of `sum`, `**` and `%`, only
  whether the result is a number can be shown, not what it is; of `sum` not even that.
- It says nothing about what files, programs and the network do, nor about memory: a program can still run out of it.

`endo FILE` needs [the same proof](contracts.md#running-only-what-is-proven), unless the file says `without proof`. So
`--prove` tells beforehand whether a file will start. A file with the line `requires proof` is proven without the
option, and then an `assume` without a proof is an error too.

## Correcting Files

`endo check --fix` writes what is missing in a `uses` into the files. For this
script

```text
println "a"
```

it prints

```text
corrected: hello.endo
ok: 1 file, no errors
```

and the script starts with `uses console` afterwards. Then it reports what is left, as without the option.

- It changes only `uses`: it adds effects, and removes those that a script or a private function declares but does not
  have. All other text stays as it is, also comments and line breaks.
- Only files that were given are changed. A module that they import and that needs a correction is named in a line
  `not corrected, since it is only imported: …`.
- A file that is a module under one name and, through a link, a script under another is not changed.
- Nothing is written before all corrections are known. A file stays as it is if its correction would bring an error
  that it did not have, or would remove a comment. An error says so, and the summary begins with `failed`, also if the
  file only had a warning.
- A file is replaced as a whole or not at all, and keeps its permissions. If one cannot be written, the others are.
  A link stays one, and the file behind it is replaced. If a file has several names (hard links), only the one that was
  given gets the new text, and a line says so. Extended attributes and access lists are not kept.
- A file with a wrong type or another error of that kind gets no correction, since its effects are not known. The files that
  import it are named: `effects not checked, since a module has errors: …`.

`--fix` cannot be combined with `--json` or `--tree`.

## Signatures

`endo check --signatures` writes down what a module offers: its types, and the types and effects of its functions, so
that a program can be judged without reading each function. For a module `Tools.endo` the file is `Tools.endoi`:

```text
# Written by 'endo check --signatures'. Do not edit.

type Config = { path: str; port: i64 }

/// Reads a config.
val load : (path: str) -> result<Config, str> uses fs.read
val largest<'a: ordered> : (xs: list<'a>) -> option<'a>
val average : (xs: list<i64>) -> option<i64>
#   requires xs != []
```

- A function without `uses` has no effects. If a parameter is a function without `uses`, as in `(f: 'a -> 'a)`, it
  takes any function, and the effects of that one are added. Anywhere else, as in `list<(unit -> unit)>`, a function type
  without `uses` means functions without effects.
- A definition whose parameters have names is a function, and its effects count when the last argument is given. For a
  value that holds a function, whose type has no names, they count at each arrow.
- Behind the name are the limits of type variables. `ordered` and `comparable` mean that values are compared,
  `functionFree` that the type holds no function, and `refFree` that it holds no `ref`, since the function makes a text
  of the value. `crosses` means that the function keeps the value for later, so the type can neither hold a `ref` nor be
  a function that uses one. Two limits stand in parentheses: `'a: (functionFree, refFree)`.
- A line `#   …` belongs to the entry above it and says what its type cannot:

    | Line | Meaning |
    |---|---|
    | `#   requires n > 0` | a clause. For `let api = half`, those of `half` are there |
    | `#   n: i64 where self > 0` | the type of a parameter with its condition; also `result: …`, `type: …`, `get: …` |
    | `#   has conditions that are not shown here` | the value can give out a function with a condition, such as one of another module |
    | `#   get` and `#   set` | a property that can be read, or written; with `uses …` if that has effects |
    | `#   get uses state` | also for a `let mut`: its value can change |
    | `#   whether it ends waits for a proof` | it reaches a loop or recursion of which nothing has proven that it ends |
    | `#   rest takes all further arguments` | a parameter `...rest` |
    | `#   may keep 'h'` | the function may still have this argument when it has returned, or nobody knows; without a name `argument 2` |
    | `#   gives 'xs' to 'f', which may keep it` | the function itself does not keep it, but nobody knows what its parameter `f` does |
    | `#   may keep what is assigned to it` | the same for a property |
    | `#   gives a new value: whoever calls it closes it` | the result is an open file, or has one in it |
    | `#   who closes the result is not known` | it can be new, or belong to something else |

  The last five are about what has to be closed: they are there only if a type can hold an open file, and for
  arguments also if it can hold code, which can use one. A type variable of an argument can stand for both. Nothing is
  said about a result that belongs to a name, or that can hold a file only by such a variable, as in
  `(xs: list<'a>) -> option<'a>`: its type tells that it comes from an argument. A function inside of a record or list
  has no such lines, although nobody knows what it keeps.

- `///` lines above a definition are copied. All other comments, also those inside of a type, are left out, and so is
  what is `private`.

Only modules have signatures: a script or session file as `FILE` is
wrong usage, and in a folder they are passed over. A module with errors, also in a module that it imports, gets no
file, and an old one stays as it is. A `Tools.endoi` that does not begin with the line above is not replaced.

Later, `endo check` without the option warns `'Tools.endoi' is out of date` if the module was asked for and now offers
something else. If the module, or one that it imports, has an error, there is nothing to compare the file with, and the
warning is `'Tools.endoi' may be out of date`.
Nothing else reads these files yet.

`--signatures` cannot be combined with `--json` or `--tree`. With `--fix`, the files are corrected first.

## Exit Status

| Status | Meaning |
|---|---|
| 0 | no errors. Warnings, and all lines with `not …`, do not change that |
| 1 | errors; also if an imported module cannot be read, if `--tree` finds no tree, or if `--fix` leaves a file as it is because its correction would do harm |
| 2 | wrong usage, a file that cannot be read or, with `--fix`, written, signatures or output that cannot be written |

## JSON

`endo check --json` prints one object on one line. Here shortened and with line breaks, for a function with a
`requires`:

```json
{
  "files": [
    {
      "file": "contract.endo",
      "diagnostics": [],
      "duties": [
        { "kind": "overflow", "line": 5, "column": 5, "endLine": 5, "endColumn": 23 }
      ],
      "dutiesKnown": true,
      "kindsNotSupported": [],
      "kindsNotSupportedKnown": true,
      "manual": [],
      "manualKnown": true,
      "effects": [],
      "effectsKnown": true,
      "unlimitedEffects": [],
      "unlimitedEffectsKnown": true,
      "waiting": [
        { "what": "requires", "line": 4, "column": 5, "endLine": 4, "endColumn": 22 }
      ],
      "waitingKnown": true
    }
  ],
  "modules": [],
  "modulesKnown": true
}
```

- `files` has the files that were asked for, `modules` those that were only imported. Both have the same fields.
- `diagnostics` has the errors and warnings, each with `severity`, `message`, `hint`, `fix`, `file` and its place.
- `fix` of a diagnostic has the changes that correct it: each has a place and the `text` that stands there afterwards.
- `waiting` has what the line `waiting for a proof` counts. `what` is the word of a clause, `loop` or `recursion`; for
  a recursion, `name` is the function.
- `effects` has the names of the effects of the top-level code. It is `null` if they are not known. An empty list means that there are none.
- `unlimitedEffects` has each place that declares or has `process` or `diverge`.
- `duties` are the places behind the line `not verified`.
- A field that ends with `Known` is `false` if the list next to it may be incomplete, because the file has errors.

Errors in the programs are part of the object. Wrong usage and files that cannot be read go to the error output, and
then there is no object. The format may still change.

## The Typed Tree

`endo check --tree FILE` prints the result of checking in the form in which it is handed on to be translated. It is
meant for work on Endo itself. It takes exactly one file, and cannot be combined with `--json`.

## A Script Named `check`

`endo check` is always this command, also if the folder has a script with the name `check`. To run such a script,
write `endo ./check`.
