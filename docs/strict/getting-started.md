---
title: Getting Started
description: Build Endo from source and write your first script.
---

# Getting Started

This guide walks you through building Endo from source, launching the shell, and writing
your first commands.

## Prerequisites

Before building, ensure you have:

- A **C++23-compatible compiler**: Clang 22+ (recommended) or GCC 14+
- **CMake 3.26** or newer
- **Git** for cloning the repository
- A Linux or macOS system (Windows support is in progress)

!!! note "Compiler Support"
    Endo uses modern C++23 features including `std::expected`, `std::format`, and `constexpr`
    extensively. CI builds it with Clang 22 on Linux and with Homebrew's current LLVM on macOS.

    A build with tests, the default, also compiles [Isoline](https://github.com/contour-terminal/isoline),
    which needs Clang 19 or newer. With an older compiler, configure with `-DENDO_TESTING=OFF` and leave
    `ENDO_ISOLINE_SHELL` off, its default.

## Build from Source

### Clone the Repository

```bash
git clone https://github.com/contour-terminal/endo.git
cd endo
```

### Configure and Build

Endo uses CMake presets for streamlined builds. For a **release build** (recommended for
daily use):

```bash
cmake --preset clang-release
cmake --build --preset clang-release
```

For a **debug build** (for development and testing):

```bash
cmake --preset clang-debug
cmake --build --preset clang-debug
```

### Build Options

The AI agent features -- LLM providers, agent mode and the MCP client -- are experimental
and **off by default**. Enable them at configure time:

```bash
cmake --preset clang-release -DENDO_ENABLE_AGENT=ON
cmake --build --preset clang-release
```

Building with them enabled also pulls in [llama.cpp](https://github.com/ggml-org/llama.cpp)
for local inference, which noticeably lengthens the first build. The official packages
(`.deb`, `.msi`, `.dmg` and the static Linux binary) do not have them. See the [AI Agent](agent/index.md) documentation.

### Install (Optional)

```bash
sudo cmake --install build/clang-release
```

## Missing for a While

After the move to the strict language, tables from the output of commands such as `docker ps`, the
debugger (`endo --dap`) and compiling to WebAssembly (`endo -o`) are not available yet. What else
changes is on the page [Moving to the New Language](migration.md).

`endo format` writes a file in the standard form, see [Formatting](format.md).

## Launch Endo

After building, launch the interactive shell:

```bash
./build/clang-release/src/shell/endo
```

You should see the Endo prompt. Try a few commands:

```endo-prompt
# Classic shell commands work as expected
echo "Hello from Endo!"
ls -la
pwd
```

## Hello World

### At the Prompt

```endo-prompt
echo "Hello, World!"
```

### As a Script

Save this as `hello.endo` and run `endo hello.endo`:

```endo
uses console

let greeting = "Hello, World!"
println greeting
# => Hello, World!
```

The `uses` line says what the script does outside of itself: here it writes to the terminal.
`endo check hello.endo` checks a file without running it.

### With String Interpolation

```endo
uses console

let name = "World"
println $"Hello, {name}!"
# => Hello, World!
```

### Combining Commands and Values

A command starts with `&`. In parentheses it gives its output as a `result<str, Error>`, and `?`
takes the text out of it, or stops the script if the command failed.

```endo
uses process, console

// Capture the output of a command and use it
let user = (& whoami)?
println $"Welcome, {user}!"

// Pipe the output of a command into functions
let entries = (& ls | (lines))? |> length
println $"Found {entries} entries"
```

## Run the Tests

To verify your build is working correctly:

```bash
ctest --preset=clang-release
```

Or for the debug build:

```bash
ctest --preset=clang-debug
```

## Configuration

Endo loads `~/.config/endo/init.endo` on startup. You can place aliases, prompt
configuration, and other setup there:

```endo-prompt
# ~/.config/endo/init.endo

# Set the prompt preset
Prompt.preset <- Prompt.Preset.EndoSignature

# Define aliases
let ll ...args = & exa -l ...args
let gs ...args = & git status ...args
```

`init.endo` is a file, so a command in it starts with `&`. If it has a mistake, Endo prints file,
line and replacement, and runs every other statement, except those that need the faulty one.

To start Endo without loading this file, use `--no-profile`:

```bash
endo --no-profile
```

## Next Steps

- [Shell Features](shell/index.md) -- Learn about interactive features, builtins, and
  structured output
- [Language Reference](language/index.md) -- Deep dive into the Endo language
- [FAQ](FAQ.md) -- Common questions about pipes, lambdas, and more
- [Examples](examples/index.md) -- Practical code examples
- [Contributing](contributing.md) -- Help shape Endo's future
