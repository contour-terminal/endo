---
title: Shell Overview
description: Endo as an interactive shell — features and usage.
---

# Shell Overview

Endo is a fully interactive shell designed for daily use. It combines familiar shell
conventions with F#-inspired functional programming.

!!! note "Missing for a while"
    Since version 0.3.0, which has a new language, these are not available yet: tables from the output
    of commands such as `docker ps`, the debugger (`endo --dap`), and compiling to WebAssembly
    (`endo -o`). Each of them says so and ends with exit code 1, except that the output of a
    command is simply plain text. What else changes is on the page
    [Moving to the New Language](../migration.md).

## Key Concepts

### One Language, at the Prompt and in Files

The prompt and `.endo` files have the same language: the same types and the same number names.
They differ in syntax only. At the prompt, a command needs no `&`, and nobody has to write effects
or contracts. In a file, a command starts with `&`, and the top-level code declares its effects in
a `uses` line.

```endo-prompt
# At the prompt: commands as in other shells
ls -la
git status && echo "clean"

# At the prompt: values and functions
let numbers = [1; 2; 3] |> map (_ * 2)
match (env "EDITOR") with
| Some e -> println $"Editor: {e}"
| None   -> println "No editor set"
```

The same in a file:

```endo
uses process, console, env

& git status

let numbers = [1; 2; 3] |> map (_ * 2)

match (env "EDITOR") with
| Some e -> println $"Editor: {e}"
| None   -> println "No editor set"
```

There is no mode switch command. What the first word of a line is decides how the line is read;
in a doubtful case, the line is an error that shows how to write both meanings.

### Structured Pipelines

Traditional shells pipe raw text between processes. Endo adds a second pipeline operator
(`|>`) that passes typed values between functions:

```endo-prompt
# Shell pipe: bytes between OS processes
cat access.log | grep 404 | wc -l

# Forward pipe: typed values between functions
[10; 25; 3; 42] |> filter (_ > 10) |> map (_ * 2)
```

You can even transition from shell to functional in a single pipeline:

```endo-prompt
ps |> filter (fun p -> contains "nginx" p.command) |> length
```

See the [FAQ](../FAQ.md) for a detailed comparison of `|` vs `|>`.

### Structured Output

`ls`, `ls DIR` and `ps` alone are shown as a table, and give records when a `|>` follows them.
With options, as in `ls -la` or `ps aux`, the system's program runs. The output of other commands
is text.
See [Structured Output](structured-output.md) for details.

## Interactive Features

### Syntax Highlighting

Endo highlights your input in real-time as you type. Keywords, strings, numbers,
operators, constructors, and builtins each have distinct colors.

### Context-Aware Completions

Press **Tab** or **Ctrl+Space** to trigger completions. Endo offers:

- **Command completion** -- builtins and executables from `$PATH`
- **File path completion** -- with tilde expansion
- **Variable completion** -- environment variables and your bindings
- **F# dot-access completion** -- `Option.map`, record fields, method-style calls
- **History-based suggestions** -- fish-style ghost text (dimmed, press Right to accept)

See [Completions](completions.md) for full documentation including writing custom completers.

### Rich Text Editing

The input field supports:

- **Multiline editing** -- Enter on an unfinished line, for example after `|` or inside a
  bracket, begins a new line. On an empty last line it submits. Alt+Enter or Shift+Enter always
  insert a newline
- **Selection** -- Shift+arrows, Ctrl+A, double-click word, triple-click line
- **Clipboard** -- Ctrl+C copy, Ctrl+V paste, Ctrl+X cut (via OSC 52)
- **Undo/Redo** -- Ctrl+Z / Ctrl+Y
- **Mouse support** -- click to position cursor, drag to select

### Tooltips and Hover

Hover the mouse over a token to see contextual information:

- Command path for external executables
- Documentation for builtins and keywords
- Type information for F# bindings
- Error details for underlined diagnostics

### Customizable Prompt

Endo ships with 10 built-in prompt presets and a modular prompt system:

```endo-prompt
Prompt.preset <- Prompt.Preset.EndoSignature
Prompt.layout <- Prompt.Layout.TwoLine
```

See [Configuration](configuration.md) for full prompt customization options.

## Key Bindings

| Key | Action |
|-----|--------|
| Enter | Submit the line; on an unfinished line, begin a new one |
| Alt+Enter / Shift+Enter | Insert newline |
| Tab | Trigger completion |
| Ctrl+Space | Trigger completion (always shows popup) |
| Up / Down | History navigation |
| Ctrl+C | Copy selection (or interrupt if no selection) |
| Ctrl+V | Paste |
| Ctrl+X | Cut |
| Ctrl+Z | Undo |
| Ctrl+Y | Redo |
| Ctrl+A / Ctrl+E | Smart cursor to line start / end |
| Ctrl+K / Ctrl+U | Kill to end / start of line |
| Ctrl+W / Ctrl+Backspace | Delete word backward (stops at `/`, `.`, `-` boundaries) |
| Alt+Backspace | Delete whole whitespace-delimited word backward |
| Ctrl+D | Delete character (or EOF on empty line) |
| Ctrl+L | Clear screen |
| Ctrl+R | History search |
| Right / End / Ctrl+E | Accept ghost text suggestion |

Use the [`bind`](builtins.md#bind) builtin to customize key bindings at runtime. In `init.endo`,
there are the functions `Shell.bind` and `Shell.unbind`.
See [Configuration: Key Bindings](configuration.md#key-bindings) for the full list of default
bindings and available actions.

## Further Reading

- [Configuration](configuration.md) -- Prompt, aliases, key bindings, and environment
- [Built-in Commands](builtins.md) -- Reference for all shell builtins
- [Completions](completions.md) -- Tab completion system and writing custom completers
- [Structured Output](structured-output.md) -- Records from `ls` and `ps`
- [Shell Integration](shell-integration.md) -- Semantic prompt marks and what Endo tells the terminal
- [Platform Differences](platform-differences.md) -- Windows vs POSIX differences
- [FAQ](../FAQ.md) -- Common questions about pipes, lambdas, and patterns
