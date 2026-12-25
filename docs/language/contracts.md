---
title: Contracts
description: requires, ensures, invariant, assert and assume, how they are checked while a program runs, and how endo check --prove proves them.
---

# Contracts

A contract says what a function needs and what it gives. The running program checks it, and
[`endo check --prove`](check.md#proving) can prove before that no check fails.

<!-- tests/docs/contracts.endo -->
```endo
uses console

let gcd (a: i64) (b: i64): i64
    requires a > 0 && b >= 0
    ensures result > 0
  =
    let mut x = a
    let mut y = b
    while y > 0 do
        invariant x > 0 && y >= 0
        decreases y
        let next = x % y
        x <- y
        y <- next
    x

println (gcd 48 18)
# => 6
```

| Clause | Where it stands | What it says |
|---|---|---|
| `requires` | between the signature and the `=` of a function | what has to hold when the function is called |
| `ensures` | the same | what holds when it gives its result, which is called `result`; also for a `None` or `Error` with which `?` leaves early |
| `invariant` | first lines of the body of a loop | what holds in front of each round, and behind the last one. In a `for`, one that names the element holds only in front of a round |
| `where` | in the type of a parameter, result, field or single value, or behind a [type](type-system.md#types-with-a-condition) | what holds for the value, which is called `self` |
| `decreases` | a function or loop | what gets smaller, so that it [ends](effects.md#what-ends) |
| `assert` | a line of its own | what holds there |
| `assume … because "…"` | a line of its own | the same, but nobody has to prove it |

`requires`, `ensures` and `invariant` can stand there several times.

## Conditions

- A condition is a `bool`. It can call functions, but these must be pure and must end.
- `requires` and `ensures` see the parameters. `invariant` and `assert` see every name around them, also those of a
  `let mut`.
- The `where` in the type of a `let mut` holds for each value that is assigned to it, at the prompt also by a later line.
- A `where` in the type of the elements of a list holds for each of them, see [below](#elements-of-a-list). It can also
  stand [inside of other types](#inside-of-other-types).
- **Whole numbers in a condition have no limits.** `requires a + b <= 100` never overflows, whatever `a` and `b` are.
  A condition can also compare whole numbers of different types, such as an `i64` with a `u8`.

## Elements of a List

<!-- tests/docs/conditions_on_elements.endo -->
```endo
uses console

let shares (parts: list<(i64 where self > 0)>): list<i64> = [for part in parts -> 100 / part]

println (shares [1; 2; 4])
# => [100; 50; 25]
```

`list<(i64 where self > 0)>` says the same as `list<i64> where forall (fun x -> x > 0) self`. It can stand in the type of
a parameter, result, single value or field, and the elements can be lists with such a type themselves.

- The running program looks at each element, so a check takes as long as the list is. That happens at each call, and
  each time that a `let mut` with such a type gets a new list: a loop that adds to it looks at the whole list in each round.
- The condition can use what the condition of the whole list could, but not a `let mut` of the block around it.
- `--prove` counts on the condition for an element that is read with `xs[i]`, by a pattern or in a `for`, and for the rest
  of a list behind `::`. It proves it for `[a; b]`, `x :: rest` and `xs @ ys` from what is known about their parts.
  All of this also works for a `forall` with a `fun` that the program writes, as in `requires forall (_ > 0) xs` or
  `if forall (_ > 0) xs then`. It also knows the elements of `[1..n]`, and what `map`, `filter`, `sort`, `sortBy`,
  `reverse`, `take`, `drop` and `distinct` give. Of the value that `fold` hands on, only its type is known.

## Inside of Other Types

<!-- tests/docs/conditions_inside_of_types.endo -->
```endo
uses console

let share (people: option<(i64 where self > 0)>): i64 =
    match people with
    | Some n -> 100 / n
    | None -> 0

println (share (Some 4))
# => 25
```

A `where` can also stand inside of `option`, `result` and a tuple, and these inside of each other and of a list.

## What a Function Gets

<!-- tests/docs/conditions_of_functions.endo -->
```endo
uses console

let onPositive (f: (i: i64 where i > 0) -> i64) (n: i64): i64 =
    if n > 0 then f n
    else 0

let share (n: i64 where n != 0): i64 = 100 / n

println (onPositive share 5)
# => 20
```

The type of `f` says that `onPositive` only calls it with a number above 0. So `onPositive` has to make sure of that, and
`share` can rely on it. A function that asks for more, such as `n > 1`, is not proven there.

- This works for the parameters of a function at the top level of a file or module. The condition can use the
  parameters of `f`, but not those of `onPositive`.
- A `where` in the type of the result of `f` is not checked yet.

## Types That Depend on Values

<!-- tests/docs/types_with_values.endo -->
```endo
uses console

type Vec<'a, 'n: i64> = list<'a> where length self == 'n
type Index<'n: i64> = i64 where self >= 0 && self < 'n

/// An index of one list is one of the other, since both have the same length.
let both (xs: Vec<str, 'n>) (ys: Vec<str, 'n>) (i: Index<'n>): str = xs[i] + ys[i]

println (both (Vec ["a"; "b"]) (Vec ["c"; "d"]) (Index 1))
# => bd
```

`'n` stands for a number and not for a type. `Index<3>` is an `i64` from 0 to 2.

- The condition is looked at where the type is written with its values: at a parameter, a result, a single value, a field, and
  inside of a list or `option`. `Index 7` alone says nothing, since nobody knows yet what `'n` is.
- An argument can be a number, a name, or an expression in parentheses, as in `Index<(length xs)>`.
- **`'n` in a signature** is computed from a parameter whose type says what it is equal to, such as `length self == 'n`. If
  there is none, `endo` says so.
- In a record that depends on values, the conditions of the fields are looked at together with the whole one. A union
  that does cannot have conditions in its cases.
- There is no `tryIndex`.

## While a Program Runs

Every condition is computed where it stands. If it is false, the program stops there, as with a division by zero:

```text
check failed: the condition of a 'requires' does not hold
```

`try … with` cannot catch this, but `finally` and `let use` still clean up. A `decreases` is not computed.

## A Proven Program

Of this search, [`endo check --prove`](check.md#proving) proves that it never reads outside of the list, that it ends, and
that what it finds is what was asked for:

<!-- tests/docs/verified_search.endo -->
```endo
uses console

/// @return Where a value stands in a sorted list.
let search (xs: list<i64>) (wanted: i64): option<i64>
    ensures match result with
    | Some at -> 0 <= at && at < length xs && xs[at] == wanted
    | None -> true
  =
    let mut low = 0
    let mut high = length xs
    let mut found: option<i64> = None
    while low < high do
        invariant 0 <= low && low <= high && high <= length xs
        invariant match found with
        | Some at -> 0 <= at && at < length xs && xs[at] == wanted
        | None -> true
        decreases high - low
        let middle = low + (high - low) / 2
        if xs[middle] == wanted then
            found <- Some middle
            low <- high
        elif xs[middle] < wanted then low <- middle + 1
        else high <- middle
    found

let primes = [2; 3; 5; 7; 11; 13; 17; 19]

println (search primes 13)
println (search primes 4)
# => Some 5
# => None
```

With `low <- middle` instead of `low <- middle + 1`, a common mistake, it does not always end, and `--prove` says so:

```text
error: this can go on for ever, for example with wanted = 0, length xs = 1324, low = 1323, high = 1324
```

It does not prove that `None` is right: nothing in the contract asks for that.

## Running Only What Is Proven

`endo FILE` runs a file only if all of it is proven: that no number gets too large, no index is wrong, each `requires`
holds, and everything ends. If something is not, it does not start:

<!-- tests/docs/requires_proof.endo -->
```endo
uses console

let share (total: i64 where self >= 0) (people: i64): option<i64> =
    if people > 0 then Some (total / people)
    else None

println (share 7 2)
println (share 7 0)
# => Some 3
# => None
```

With `: i64 = total / people` instead, there is no output, but the error of [`endo check --prove`](check.md#proving):

```text
share.endo:3:61: this can divide by zero, for example with total = 0, people = 0 (look first whether the divisor is 0)
endo: share.endo did not start, since it is not proven; the line 'without proof' in it lets it run with checks, and so does: endo --unproven share.endo
```

A line of the file can say something else. It stands before the first statement, behind `uses`:

| The file says | `endo FILE` | Another file that imports it |
|---|---|---|
| nothing | needs a proof | needs one, too |
| `requires proof` | needs a proof, also with `--unproven` | can never run without one |
| `without proof` | runs with its checks: a wrong number or index stops it at that place | needs none for it, unless it says `requires proof` itself |

- `requires proof` counts for the file and for all modules that it imports. `endo check` proves such a file without an
  option.
- `endo --proven FILE` asks for a proof also of files that say `without proof`.
- The running program computes the proven checks all the same. So if the prover ever made a mistake, the program would stop
  instead of going on with something wrong. `endo --omit-proven-checks FILE` leaves them out, for a program that has to be
  as fast as possible. What is not proven keeps its checks, and so does each `requires` of a module.
- An `assume` and a condition that is [only read so far](#what-does-not-work-yet) need `without proof`, since nothing
  proves them. So does a loop or recursion that is not shown to end, unless the file says `uses diverge`.
- The prompt, `endo -c` and session files such as `init.endo` run without a proof.
- What Z3 has shown is kept in the folder `endo/proofs` of your caches, such as `~/.cache`, so a program that has not
  changed starts without asking it again. You can delete that folder at any time.
- The checks stay in the running program.

### When a Proof Is Missing

A right program can lack a proof, since Z3 sees only what the contracts say. Two things help:

**A step in between.** An `assert` is proven by itself, and what follows can rest on it. Put it in front of the place
that has no proof, and say what you know there:

<!-- tests/docs/proof_step.endo -->
```endo
uses console

/// The middle of two indices.
let middle (low: i64) (high: i64): i64
    requires 0 <= low
    requires low <= high
    ensures low <= result && result <= high
  =
    let half = (high - low) / 2
    assert 0 <= half && half <= high - low
    low + half

println (middle 10 21)
# => 15
```

**A fact as a function.** Its `ensures` is the fact, and its body the proof: what it calls, also itself for a smaller
number, may be used. Whoever calls it knows the fact from there on:

<!-- tests/docs/proof_lemma.endo -->
```endo
uses console

/// A product of two numbers from 0 on is one, too.
let productIsNatural (a: i32) (b: i32): unit
    requires a >= 0 && b >= 0
    ensures i64 a * i64 b >= 0
  = ()

let area (width: i32) (height: i32): i64
    requires width >= 0 && height >= 0
    ensures result >= 0
  =
    productIsNatural width height
    i64 width * i64 height

println (area 3 4)
# => 12
```

If neither helps, `without proof` lets the file run with its checks.

**What a proof does not cover:**

- What comes from outside. A file can be missing and a server can be down; the program gets an `Error` and has to handle
  it.
- A contract that says something else than you mean.
- Memory: a program can still run out of it.
- Mistakes in Endo, Isoline or Z3 themselves.

## What Does Not Work Yet

- A `fun` that is passed on checks its condition each time it is called. For one with a single parameter, `--prove` knows
  what it gets from `map`, `filter`, `each`, `forall`, `exists`, `find`, `groupBy` and `sortBy`: the elements of the list,
  as in `map (fun (x: i64 where self > 0) -> 10 / x) xs`. For any other
  function, [its type has to say it](#what-a-function-gets).
- A `where` inside of any other type, as in `seq<(i64 where self > 0)>` or `Box<(i64 where self > 0)>` for a type `Box<'a>` of
  a program, or around a type variable, as in `type Box<'a> = { value: 'a where … }`, is read, but not checked. A program
  with one does not run. Give the type a name, as in `type Port = i64 where …`: then `Box<Port>` works, and `--prove`
  knows the condition of what comes out of it.
- The same goes for conditions in a file that declares a type `list`, `option` or `result`, or a case `Some`, `Ok` or
  `Error`, of its own, and for the condition of a variable that a file of the prompt defines twice.
- Only what stands below a type can make a value of it with `Port n` or `tryPort n`. A program that does so above the
  type does not run.
- `requires` belongs to functions, not to a plain value.
