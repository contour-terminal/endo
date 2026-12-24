# Endo for Visual Studio Code

Language support and debugging for the [Endo](https://github.com/contour-terminal/endo) shell language.

## Features

- **Syntax highlighting** -- TextMate grammar covering keywords, strings (shell-style, literal, and F#-style interpolated), numbers, size/timespan literals, comments, operators, and types
- **Language intelligence** (via LSP) -- mistakes with quick fixes, hover info, completions, signature help, go-to-definition, references, rename, outline, call hierarchy, inlay hints, formatting
- **Debugging** -- breakpoints on lines, with conditions, hit counts and log messages, steps, pause, the
  stack, variables with their types, and watches
- **Code snippets** -- common patterns like `let`, `fun`, `match`, `if`, `for`, `type`, `seq`, `try`
- **Zero-config F5** -- press F5 on any `.endo` file to debug it immediately, no `launch.json` required

## Requirements

- The `endo` binary must be available on your `PATH`, or configure `endo.path` in settings to point to it.

## Quick Start

1. Install the extension
2. Open any `.endo` file
3. Press **F5** to start debugging

## Settings

| Setting | Default | Description |
|---------|---------|-------------|
| `endo.path` | `"endo"` | Path to the endo binary |
| `endo.lsp.enable` | `true` | Enable the language server |
| `endo.lsp.trace` | `"off"` | Trace LSP communication (`"off"`, `"messages"`, `"verbose"`) |

## launch.json Configuration

```json
{
  "type": "endo",
  "request": "launch",
  "name": "Launch Endo Script",
  "program": "${file}",
  "args": [],
  "stopOnEntry": false,
  "noDebug": false
}
```

| Attribute | Type | Default | Description |
|-----------|------|---------|-------------|
| `program` | string | *required* | Path to the `.endo` script |
| `args` | string[] | `[]` | Arguments passed to the script |
| `stopOnEntry` | boolean | `false` | Pause at the first line |
| `noDebug` | boolean | `false` | Run without debugging |

## Documentation

See the [documentation](https://endo-lang.org/debugging/) of the debugger and of the Endo language.
