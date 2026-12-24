---
title: Checking Files
description: The command endo check, its options, its output and its exit status.
---

# Checking Files

`endo check` checks files in the strict language without running them. It changes no file, except with `--fix`.

```bash
endo check build.endo            # one file
endo check build.endo tools      # a file, and every .endo file in a folder and below
endo check --json tools          # one JSON object for other programs
endo check --fix tools           # corrects the `uses` of the files, then checks them
```

In a folder, hidden folders and those named `build` or `node_modules` are left out. Modules that a file imports are
checked too.

!!! note

    The older `endo --check FILE` checks a file in the language that `endo FILE` runs today, not in this one.

## Options

| Option | Meaning |
|---|---|
| `--module-path=DIR` | looks for modules in this folder too. Can be given several times |
| `--fix` | writes what corrects a missing or wrong `uses` into the files, see [below](#correcting-files) |
| `--json` | prints one JSON object with all results instead of text |
| `--tree` | prints the typed tree of one file, see [below](#the-typed-tree) |
| `-h`, `--help` | prints a short help |

Where modules are searched is described under [Modules](modules-and-imports.md#where-modules-are-searched).

## Output

For the sample `average.endo` of the [start page](index.md#a-first-program):

```text
ok: 1 file, no errors
not verified: 2 places still need a proof
not checked yet in any file: effects (uses), whether loops and recursion end
```

With an error, the first line begins with `failed`, and the errors stand above it:

```text
error: the two sides have different types: i64 and f64
  --> area.endo:4:10
  | println (area + 0.5)
             ^^^^^^^^^^
  fix: convert one side, as in 'f64 n'
failed: 1 file, 1 error
not counted because of errors in 1 file: places to prove, kinds not supported yet
not checked yet in any file: effects (uses), whether loops and recursion end
```

The last line is always there, except with `--fix`. Any other line that would count nothing is left out. These lines can follow the first
one:

| Line | Meaning |
|---|---|
| `not verified: 2 places still need a proof` | places where the running program could stop: a number that may not fit, a division by zero, an index, a negative exponent, shifting by too many bits, `unreachable`. `endo check` does not judge whether they can go wrong. The program tests each of them when it runs |
| `waiting for a proof: 1 clause` | clauses that are only read so far: `requires`, `ensures`, `where`, `decreases`, `invariant`, `assert`, `assume`. See below. With `--fix`, also loops and functions that call themselves and have something that seems to get smaller, but nothing has proven that they end. Each of these has a line with its place, and a `decreases` counts with them |
| `not supported yet: …` | names something that the checker cannot translate yet, such as `tryPort`. The file has no errors because of it, but cannot be translated |
| `may do anything: 3 files use process` | only with `--fix`: files that start other programs, or declare that they may |
| `may never finish: 1 file uses diverge` | only with `--fix`: files with something that nothing shows to end, or that declare it |
| `manual resources: 1` | values bound with `let manual`, which nothing closes by itself |
| `not counted because of errors in …` | what is not known, since a file has errors |
| `not checked yet in any file: …` | what `endo check` does not look at in any program, whatever the program declares: whether a `uses` is missing or incomplete, and whether loops and recursive functions end |

In the conditions of such clauses, only the names are checked: an unknown name is an error. Types and fields are
not, so `requires n > "a"` for a number `n` is not reported. Nothing says whether a condition holds. A program with
such a clause, or with any [type with a condition](type-system.md#types-with-a-condition), cannot run
before `endo check` can check such conditions.

`at least` stands in front of a number if a part of it is not known. Places in imported modules are counted too.

**`ok` does not mean that the program is proven to be right.** It means that no error was found among those that
`endo check` looks for: names, types outside of conditions, missing cases and ignored results. See [What Is
Checked](index.md#what-is-checked).

## Correcting Files

`endo check --fix` checks effects and endings too, and writes what is missing in a `uses` into the files. For this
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
  that it did not have, or would remove a comment. An error says so.
- A file is replaced as a whole or not at all, and keeps its permissions. If one cannot be written, the others are.
- A file with a wrong type or another error of that kind gets no correction, since its effects are not known.

`--fix` cannot be combined with `--json` or `--tree`.

## Exit Status

| Status | Meaning |
|---|---|
| 0 | no errors. Warnings, and all lines with `not …`, do not change that |
| 1 | errors; also if an imported module cannot be read, if `--tree` finds no tree, or if `--fix` leaves a file as it is because its correction would do harm |
| 2 | wrong usage, a file that cannot be read or, with `--fix`, written, or output that cannot be written |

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
      "effects": null,
      "effectsKnown": false,
      "unlimitedEffects": [],
      "waiting": [
        { "what": "requires", "line": 4, "column": 5, "endLine": 4, "endColumn": 22 }
      ],
      "waitingKnown": true
    }
  ],
  "modules": [],
  "modulesKnown": true,
  "notCheckedInAnyFile": ["effects (uses)", "whether loops and recursion end"]
}
```

- `files` has the files that were asked for, `modules` those that were only imported. Both have the same fields.
- `diagnostics` has the errors and warnings, each with `severity`, `message`, `hint`, `fix`, `file` and its place.
- `fix` of a diagnostic has the changes that correct it: each has a place and the `text` that stands there afterwards.
- `waiting` has what the line `waiting for a proof` counts. `what` is the word of a clause, `loop` or `recursion`; for
  a recursion, `name` is the function.
- `effects` has the names of the effects of the top-level code. It is `null` if they are not known, which is always so
  as long as effects are not checked. An empty list means that there are none.
- `unlimitedEffects` has each place that declares or has `process` or `diverge`.
- `duties` are the places behind the line `not verified`.
- `notCheckedInAnyFile` has what the last line of the text names. It is the same for every program.
- A field that ends with `Known` is `false` if the list next to it may be incomplete, because the file has errors.

Errors in the programs are part of the object. Wrong usage and files that cannot be read go to the error output, and
then there is no object. The format may still change.

## The Typed Tree

`endo check --tree FILE` prints the result of checking in the form in which it is handed on to be translated. It is
meant for work on Endo itself. It takes exactly one file, and cannot be combined with `--json`.

## A Script Named `check`

`endo check` is always this command, also if the folder has a script with the name `check`. To run such a script,
write `endo ./check`.
