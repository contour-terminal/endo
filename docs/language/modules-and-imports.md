---
title: Files and Modules
description: Kinds of files, modules, imports, visibility, and which features of the old language files keep.
---

# Files and Modules

## Kinds of Files

The name of a file decides what it is:

| Kind | Which files | What it is for |
|---|---|---|
| module | the name begins with a capital letter, such as `Tools.endo` | is imported by other files, and cannot be run |
| session file | `init.endo`, `.local-env.endo`, and completers, which lie in a folder `completers` | the shell runs it at a certain moment |
| script | every other file, also one without `.endo` | is run, and cannot be imported |

All three are in the language that these pages describe. What is typed at the prompt has a syntax of its own: see the [shell
overview](../shell/index.md). Completers are described under [Completions](../shell/completions.md).

## Scripts

A script runs from top to bottom.

<!-- tests/docs/script_arguments.endo -->
<!-- endo-no-check -->
```endo
uses console

let greeting (names: list<str>): str =
    match names with
    | [] -> "Hello, nobody!"
    | [name] -> $"Hello, {name}!"
    | first :: rest -> $"Hello, {first} and {length rest} more!"

println (greeting args)
# => Hello, nobody!

if length args > 5 then exit 2
```

- `args` is the list of arguments, without the name of the script. There is no `$1`. Modules have no `args`.
- `exit n` ends the script with the exit code `n`, from 0 to 255. Any other number gives 255. It is allowed only at
  the top level of a script, not in a function.
- A script that ends normally has the exit code 0. One that a [failed command](command-execution.md#failure) ends
  has the code of the command.
- A name must be defined above its first use. A later `let` with the same name hides the earlier one.
- A value that nobody uses, such as a line with only `42`, is an error. So is `f` where `f ()` is meant.

### The `uses` Line

A script and a session file say in front of the first statement what they do outside of themselves:

| Effect | Covers |
|---|---|
| `console` | input and output of the terminal, the clipboard |
| `fs.read`, `fs.write` | files and directories |
| `net` | the network |
| `process` | starting programs, sending signals. It includes all others, since a program can do anything |
| `env` | environment variables, the working directory, user and host |
| `clock`, `random` | time and random numbers |
| `state` | data that several functions change |
| `diverge` | may never end |

In a function, `uses` stands behind the signature: `let load (path: str): result<str, str> uses fs.read = …`.

!!! warning "Read, not checked"

    `endo check` does not compare `uses` with what the program does. A missing, incomplete or misspelt `uses` is not
    reported yet, except for one in the wrong place. The line `not checked yet` in its output counts them.

### Comments

`#`, `//` and `(* … *)` start comments. On the line of a command, `//` needs a space behind it, see [Commands in
files](command-execution.md#comments).

## Modules

A module is a file that others import. This is `Prices.endo`:

<!-- endo-no-check -->
```endo
# file: Prices.endo
let private taxRate = 0.2

/// The price with tax.
let withTax (price: f64): f64 = price * (1.0 + taxRate)
```

And a script next to it:

<!-- endo-no-check -->
```endo
uses console

import Prices

println (Prices.withTax 10.0)
# => 12.0
```

- Everything that is not `private` is exported. The types of an exported function must be written out. The error for
  a missing one shows how.
- A module defines each name once.
- A module cannot run commands at its top level, and has no `args`. Its top-level code is meant to have no effects
  at all, so that importing it does nothing, and it has no `uses` line; one is an error. That it has no effects is
  not checked yet, except for commands.
- A script cannot be imported: `'tool' is a script and cannot be imported`.
- Modules cannot import each other in a circle.
- A file `Prices.endoi` beside the module does not change what an import means. If `endo check --signatures` has written
  it, it shows what the module [offers](check.md#signatures). Any other one gives a warning at the import.

### Where Modules Are Searched

`import Prices` looks for `Prices.endo`

1. next to the file with the `import`; if that file was reached through a symbolic link, first next to the real file,
   then next to the link;
2. in each folder given with `--module-path=DIR`;
3. in `~/.config/endo/modules`, or in `$XDG_CONFIG_HOME/endo/modules` if that variable is set; on Windows in
   `%APPDATA%\endo\modules`;
4. among the modules that come with Endo, such as `String`.

`import Net.Http` looks for `Net/Http.endo` in the same places, and its names are written in full: `Net.Http.get`. A
missing module is an error that lists the files that were tried.

### `open`

`open` makes the names of a module usable without its name in front. `open M with (a, b)` does so for some names
only. The module must be imported or defined before.

<!-- tests/docs/inline_modules.endo -->
<!-- endo-no-check -->
```endo
uses console

module Celsius =
    let private factor = 1.8
    let toFahrenheit (degrees: f64): f64 = degrees * factor + 32.0

module Text =
    let shout (text: str): str = toUpper text + "!"

println (Celsius.toFahrenheit 100.0)
# => 212.0

open Text

println (shout "hot")
# => HOT!
```

- `module X =` defines a module inside of a file. Its functions may leave out their types if the file is a script.
- `import`, `open`, `module` and `type` stand at the top level of a file, not in a function.
- If two opened modules have the same name in them, using it is an error that shows both full names.
- A name that the file itself defines counts more than an opened one, also above its definition: there the use is an
  error, and never means the opened name.
- A file must not define a module with the name of one that it imports.
- There is no `import M as N` and no `import M with (…)`.

### What a File Sees

A file sees its own definitions, those of the modules it imports, and the standard library. It does not see what was
defined at the prompt, nor what the modules that it imports have imported themselves.

Its own names go first: a file that defines `map` uses its own `map` from there on.

## Which Features of the Old Language Files Keep

This table is for readers who know the language that `endo FILE` ran before version 0.3.0. Where a feature is gone, the error
usually names the replacement.

| Old | In files |
|---|---|
| `let export X = …` | stays, in scripts and session files; in a module it is an error. The value is a text, a truth value or a number |
| `export X`, `let global` | removed; use `let export`, or a module |
| properties with `get` and `set` | stay |
| `module X =`, `open` | stay |
| `break`, `continue` | stay |
| sizes and times such as `10MB`, `90s` | stay |
| calling a function by its name alone | only at the prompt; write `f ()` |
| a command without `&` | only at the prompt; see [Commands in files](command-execution.md) |
| a value such as `42` as a statement | only at the prompt; an unused value is an error |
| `return` | removed; the last expression of a function is its result |
| `shape.radius` on a union | only if every case has the field; otherwise `match` |
| `x == y :: rest` | reads as `x == (y :: rest)` |
| `"=" * 40` | `repeat 40 "="` |
| `let f x = x?` | write the wrapping: `Ok (x?)` or `Some (x?)` |
| `int`, `float`, `string` | `i64`, `f64`, `str` |
| `let passthrough` | removed; a command in the last line of a function prints |
| `"Hello, $name"` | an error; write `$"Hello, {name}"`, or `\$` for a dollar sign |
| `exec path args` | stays, and gives a `result` |
| `$1`, `$@` | the list `args` |
| `source`, `run_script` | `import` for a module; `& "./other.endo"` for a script |
