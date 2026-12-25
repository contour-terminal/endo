---
title: What Endo Promises
description: What endo checks, what it only trusts, and which holes in its checks are known.
---

# What Endo Promises

[Safety](../safety.md) shows what Endo proves. No check is better than what it rests on. This page says what that is,
and where the checks still have holes.

## What Is Checked Before a Program Runs

- **Names and types.** A script with a mistake in them does not start.
- **[Effects](effects.md).** A function does nothing outside of itself that its `uses` does not say, except for what a
  function that it is given does.
- **[Contracts](contracts.md#running-only-what-is-proven).** `endo FILE` proves that no number gets too large, no
  division is by zero, no index is wrong, each `requires` holds, and each loop ends. A file with the line `without proof`,
  the prompt and session files are only checked while they run.

## What Is Checked While It Runs

What is not proven before is checked at its place, and a wrong one stops the program there: whole numbers that get too
large, divisions, indices, conversions, floating point results that are no number, `requires`, `ensures`, `invariant`,
`assert` and `assume`. Only a floating point number that gets too large goes on, as `inf`.

## What Is Trusted

Nobody proves these. A mistake in one of them can make a promise of this page wrong:

- the checker itself, the solver [Z3](https://github.com/Z3Prover/z3), and the part of endo that puts questions to it,
- what turns a program into machine code: endo's code generator and
  [Isoline](https://github.com/contour-terminal/isoline),
- the compiler that built endo, and the machine code of the library inside of it. The library itself is checked like
  any program,
- what built-in functions such as `File.open` say about their effects,
- the proofs that endo has kept from earlier runs, which are files of the user. Whoever can change them can also
  change the program,
- the operating system,
- for [threads](threads.md), that what the threads of endo itself share is guarded: ThreadSanitizer looks for mistakes
  there while tests run, but that is no proof.

## What to Look At

[`endo check`](check.md) counts these, since a person has to judge them:

- `assume`: what follows from it counts as proven,
- `let manual`: the program closes the value itself,
- the effect `process`: a started program can do anything,
- the effect `diverge`: nobody has shown that it ends.

## Known Holes

**A function can close a file that it is only lent.** Its type does not say so. The next use then gives an error as a
value, so nothing breaks in silence:

<!-- tests/docs/hole_closed_inside.endo -->
<!-- endo-no-check -->
```endo
uses console, fs.read, fs.write

let shut (file: FileHandle): unit
    uses fs.write
  = ignore (File.close file)

let firstLine (path: str): result<unit, str>
    uses console, fs.read, fs.write
  =
    let use file = (File.open path "r")?
    shut file
    println (File.readLine file)
    Ok ()

ignore (firstLine "notes.txt")
```

**A `let manual` that is never closed is not noticed.** The system closes the file when the program ends:

<!-- tests/docs/hole_manual.endo -->
<!-- endo-no-check -->
```endo
uses console, fs.read, fs.write

let forget (path: str): result<unit, str>
    uses console, fs.read, fs.write
  =
    let manual file = (File.open path "r")?
    println (File.readLine file)
    Ok ()

ignore (forget "notes.txt")
```

A type of your own does not have these holes if it is an [`own type`](ownership.md). Files do not use that yet.

## What Endo Does Not Promise

- That memory and stack are enough. If they run out, the program stops, and nothing is cleaned up.
- That two programs do not wait for each other for ever.
- That what files, the network or other programs give is right.
- That a contract says what was meant.
