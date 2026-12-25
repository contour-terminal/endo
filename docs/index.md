---
title: Endo Shell
description: A cross-platform shell and scripting language that proves scripts safe before they run.
---

<div class="hero" markdown>

![Endo logo](assets/images/endo-icon-light.svg#only-light){ .hero-logo }
![Endo logo](assets/images/endo-icon.svg#only-dark){ .hero-logo }

# **Endo**

A cross-platform shell whose scripts are **proven safe before they run**.

[Get Started](getting-started.md){ .md-button .md-button--primary }
[Safety](safety.md){ .md-button }

</div>

---

## Safe Before It Runs

Endo proves a script before it starts it. No division by zero, no index outside of a list, no number that gets too large,
no broken contract and no loop without an end: **if one of them is possible, nothing of the script runs.**

<!-- tests/docs/proven_share.endo -->
```endo
uses console

/// What each person pays, and never more than there is to pay.
let share (total: i64) (people: i64): i64
    requires total >= 0 && people > 0
    ensures result >= 0 && result <= total
  = total / people

println (share 90 4)
# => 22
```

Write `share 90 0` instead, and there is no crash half way through. The script does not start:

```text
share.endo:9:10: this can break a 'requires' of the function (look first whether its condition holds)
```

That is formal verification, a proof for every input, done by Endo itself with the theorem prover Z3. The prompt stays as
quick as any other: what you type there runs at once.

[How Endo keeps scripts safe](safety.md){ .md-button }
[Proven examples](examples/safety.md){ .md-button }

---

!!! warning "Early Development"

    Endo is under active development. The language, builtins, and APIs may change.
    Feedback and contributions are very welcome!

!!! note "Missing for a while"
    Since version 0.3.0, which has a new language, tables from the output of commands such as `docker ps`
    and compiling to WebAssembly are not available yet. What else changes is on the
    page [Moving to the New Language](migration.md).

## What Is Endo?

Endo is an interactive shell and scripting language that combines familiar command-line
conventions with ideas from functional programming — primarily F#. It runs natively on
Linux, macOS, and Windows.

<div class="grid cards" markdown>

-   :material-shield-check: **Contracts and Proofs**

    ---

    `requires` and `ensures` say what a function needs and gives. Endo [proves](language/contracts.md) them for every
    input before the script runs.

-   :material-eye-check: **No Hidden Effects**

    ---

    A script says at its top whether it writes files, uses the network or starts programs. If it
    [does more](language/effects.md), it does not start.

-   :material-key-variant: **One Owner**

    ---

    Values can have [one owner](language/ownership.md): closed exactly once, and never used after that. Without a word
    about lifetimes.

-   :material-memory: **Threads Without Data Races**

    ---

    Threads share [buffers](examples/systems.md) without a copy, and nobody can change one while others look at it. Locks
    cannot wait for each other in a circle.

-   :material-function-variant: **F#-Inspired Language**

    ---

    Pipe operators, pattern matching, immutable-by-default bindings, and first-class
    functions form the core of the language.

-   :material-bash: **Familiar Shell Conventions**

    ---

    Run commands, redirect output, glob files, chain with `&&` and `||`. Everyday shell
    usage works the way you'd expect at the prompt.

-   :material-pipe: **Structured Pipelines**

    ---

    Pipelines pass typed values between functions, so data stays intact from source to sink.

-   :material-laptop: **Cross-Platform**

    ---

    Runs on Linux, macOS, and Windows without a compatibility layer. A script that starts
    other programs needs them on each of these systems.

-   :material-tab: **Context-Aware Completions**

    ---

    Tab completions are informed by the type system, offering relevant suggestions based on
    what a command or function expects.

-   :material-alert-circle-check: **Explicit Error Handling**

    ---

    Result types (`Ok`/`Error`) and option types (`Some`/`None`) make error paths visible
    and composable.

</div>

---

## A Quick Taste

**At the prompt:**

```endo-prompt
# It's still a shell -- run anything
ls -la
git status && echo "All clean"

# Bindings and string interpolation
let name = "world"
println $"Hello, {name}!"

# Structured builtins return typed records — no text parsing needed
ps |> filter (fun p -> contains "endo" p.command) |> length
|> fun n -> println $"Found {n} endo processes"
```

**Functional data processing:**

```endo
uses console

// Placeholder lambdas keep pipelines concise
println ([10; 25; 3; 42; 7] |> filter (_ > 10) |> map (fun (x: bigint) -> x * 2))
# => [50; 84]

// Curried functions and partial application
let add (x: bigint) (y: bigint) = x + y
let add10 = add 10
println ([1; 2; 3] |> map add10)
# => [11; 12; 13]

// Function composition
let double: bigint -> bigint = _ * 2
let inc: bigint -> bigint = _ + 1
let doubleThenInc = double >> inc
println (doubleThenInc 5)
# => 11
```

**Pattern matching:**

```endo
uses console, env

// Option types for safe value handling
match (env "EDITOR") with
| Some editor -> println $"Using {editor}"
| None        -> println "No editor set"

// Result types for explicit error handling
let safeDiv (x: bigint) (y: bigint) =
    if y == 0 then Error "division by zero"
    else Ok (x / y)

match safeDiv 10 0 with
| Ok n    -> println $"Result: {n}"
| Error e -> println $"Failed: {e}"
```

**Lists, ranges, and comprehensions:**

```endo
uses console

// Ranges and comprehensions
let squares = [for x in [1..10] -> x * x]
let evens = [for x in [1..20] when x % 2 == 0 -> x]
println evens
# => [2; 4; 6; 8; 10; 12; 14; 16; 18; 20]

// Recursive processing with pattern matching
let rec sum (acc: bigint) (lst: list<bigint>): bigint =
    match lst with
    | [] -> acc
    | head :: tail -> sum (acc + head) tail

println (sum 0 [1; 2; 3; 4; 5])
# => 15
```

`bigint` numbers have no limits. Arithmetic on `i64` has to stay in range: see
[Number Types](language/index.md).

---

## Quick Links

- [Getting Started](getting-started.md) -- Build from source and write your first Endo script
- [Safety](safety.md) -- Contracts, proofs, effects and owners
- [Language Reference](language/index.md) -- Complete language documentation
- [Shell Features](shell/index.md) -- Interactive shell capabilities
- [Examples](examples/index.md) -- Real-world code examples
- [FAQ](FAQ.md) -- Frequently asked questions
- [Roadmap](roadmap/index.md) -- Development plans and progress

---

## License

Licensed under the Apache License 2.0. See [LICENSE](https://github.com/contour-terminal/endo/blob/master/LICENSE) for details.
