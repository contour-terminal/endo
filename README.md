<div align="center">

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/images/endo-icon.svg">
  <img src="docs/assets/images/endo-icon-light.svg" alt="Endo logo" width="160">
</picture>

# Endo

**A cross-platform shell whose scripts are proven safe before they run.**

[![Linux](https://img.shields.io/badge/Linux-supported-brightgreen?logo=linux&logoColor=white)](#installation)
[![macOS](https://img.shields.io/badge/macOS-supported-brightgreen?logo=apple&logoColor=white)](#installation)
[![Windows](https://img.shields.io/badge/Windows-supported-brightgreen?logo=windows&logoColor=white)](#installation)
[![License](https://img.shields.io/badge/license-Apache--2.0-blue)](#license)

---

[Getting Started](#getting-started) · [Features](#features) · [Examples](#examples) · [Documentation](https://endo-lang.org/) · [Installation](#installation) · [Contributing](#contributing)

</div>

> **Early Development** — Endo is under active development. The language, builtins, and APIs
> may change. Feedback and contributions are very welcome!

> **Missing for a while:** tables from the output of commands such as `docker ps` and compiling to
> WebAssembly (`endo -o`).

## What Is Endo?

Endo is an interactive shell and scripting language that combines familiar command-line
conventions with ideas from functional programming — primarily F#. It runs natively on
Linux, macOS, and Windows.

- **Proven before it runs** — contracts and formal verification for scripts, see [Safety](https://endo-lang.org/safety/)
- **Structured pipelines** — data flows as typed values, not only plain text
- **Pattern matching and algebraic types** — `Option`, `Result`, discriminated unions
- **Type inference** — types are checked but rarely need to be written
- **Familiar at the prompt** — redirects, globs, `&&`/`||`, and command execution work as expected

## Safe Before It Runs

Endo proves a script before it starts it. No division by zero, no index outside of a list, no number that gets too large,
no broken contract and no loop without an end: **if one of them is possible, nothing of the script runs.**

```fsharp
uses console

/// What each person pays, and never more than there is to pay.
let share (total: i64) (people: i64): i64
    requires total >= 0 && people > 0
    ensures result >= 0 && result <= total
  = total / people

println (share 90 4)
# => 22
```

With `share 90 0` instead, the script does not start:

```text
share.endo:9:10: this can break a 'requires' of the function (look first whether its condition holds)
```

That is formal verification, a proof for every input, done by Endo itself with the theorem prover Z3. A script also says
which effects it has, such as writing files, and values can have one owner. The prompt needs no proof: what you type there
runs at once. [Safety](https://endo-lang.org/safety/) tells more, also what a proof does not cover.

## Features

### F#-Inspired Language

Pipe operators, pattern matching, immutable-by-default bindings, and first-class functions
form the core of the language.

### Familiar Shell Conventions

Run commands, redirect output, glob files, chain with `&&` and `||`. Everyday shell usage
works the way you'd expect at the prompt. In `.endo` files a command starts with `&`.

### Structured Pipelines

Pipelines pass typed values between functions, so data stays intact from source to sink.

### Cross-Platform

Runs on Linux, macOS, and Windows without a compatibility layer. A script that starts other
programs needs them on each of these systems.

### Context-Aware Completions

Tab completions are informed by the type system, offering relevant suggestions based on
what a command or function expects.

### Explicit Error Handling

Result types (`Ok`/`Error`) and option types (`Some`/`None`) make error paths visible
and composable.

## Examples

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

**Cross-platform scripting:**

```endo
uses console, env, fs.write

// Works the same on Linux, macOS, and Windows
let config_dir =
    match (env "OS") with
    | Some "Windows_NT" -> "C:/Users/endo/config"
    | _                 ->
        let home = (env "HOME") ?| "/tmp"
        $"{home}/.config/endo"

& mkdir -p (config_dir)
```

## Getting Started

```bash
# Clone and build
git clone https://github.com/contour-terminal/endo.git
cd endo
cmake --preset clang-release
cmake --build --preset clang-release

# Launch
./build/clang-release/src/shell/endo
```

## Installation

### From Source

```bash
git clone https://github.com/contour-terminal/endo.git
cd endo
cmake --preset clang-release
cmake --build --preset clang-release
sudo cmake --install build/clang-release
```

The experimental AI agent features are off by default, also in the packages below; build from
source with `-DENDO_ENABLE_AGENT=ON` at configure time to include them.

### Debian / Ubuntu (`.deb`)

Each [release](https://github.com/contour-terminal/endo/releases) ships a `.deb`
built against the latest Ubuntu LTS, plus a matching `.ddeb` with debug symbols:

```bash
sudo apt install ./endo_<version>_amd64.deb
# optional, for debugging / crash reports:
sudo apt install ./endo-dbgsym_<version>_amd64.ddeb
```

The package also installs a desktop entry and the Endo icon, so Endo shows up in your
application menu and opens in your terminal emulator.

To build the package yourself (requires Docker):

```bash
./scripts/package-deb.sh dist   # writes dist/endo_<version>_amd64.deb (+ .ddeb)
```

### Other Package Managers

> Coming soon — Homebrew, Scoop, and RPM packages are on the roadmap.

## Contributing

Contributions are welcome — bug reports, feature ideas, documentation improvements, or code.

1. Fork the repository
2. Create a feature branch (`git checkout -b feature/amazing-thing`)
3. Commit your changes
4. Open a pull request

Please see [CONTRIBUTING.md](docs/contributing.md) for detailed guidelines.

## License

Licensed under the Apache License 2.0. See [LICENSE](LICENSE) for details.

---

<div align="center">

[endo-lang.org](https://endo-lang.org/)

</div>
