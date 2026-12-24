# Endo for Visual Studio Code

Language support for the [Endo](https://github.com/contour-terminal/endo) shell language.

## Features

- **Syntax highlighting** -- TextMate grammar covering keywords, strings (shell-style, literal, and F#-style interpolated), numbers, size/timespan literals, comments, operators, and types
- **Language intelligence** (via LSP) -- mistakes with quick fixes, hover info, completions, signature help, go-to-definition, references, rename, outline, call hierarchy, inlay hints, formatting
- **Code snippets** -- common patterns like `let`, `fun`, `match`, `if`, `for`, `type`, `seq`, `try`

## Requirements

- The `endo` binary must be available on your `PATH`, or configure `endo.path` in settings to point to it.

## Quick Start

1. Install the extension
2. Open any `.endo` file

## Settings

| Setting | Default | Description |
|---------|---------|-------------|
| `endo.path` | `"endo"` | Path to the endo binary |
| `endo.lsp.enable` | `true` | Enable the language server |
| `endo.lsp.trace` | `"off"` | Trace LSP communication (`"off"`, `"messages"`, `"verbose"`) |

## Debugging

There is no debugger for now, see [endo#207](https://github.com/contour-terminal/endo/issues/207).

## Documentation

See the [full documentation](https://endo-lang.org/) of the Endo language.
