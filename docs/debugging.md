---
title: Debugging
description: Stop an Endo file at a line, step through it and look at its variables, from your editor.
---

# Debugging

`endo --dap` lets an editor debug an `.endo` file. It speaks the
[Debug Adapter Protocol](https://microsoft.github.io/debug-adapter-protocol/), as VS Code, Neovim, Emacs and other
editors do. You do not start it yourself: the editor does.

## VS Code

Install the extension from `editors/vscode`, open an `.endo` file, click beside a line to set a breakpoint, and
press F5. You need no `launch.json`. With one, you can pass arguments:

```json
{
  "type": "endo",
  "request": "launch",
  "name": "With arguments",
  "program": "${file}",
  "args": ["first", "second"],
  "stopOnEntry": true
}
```

If `endo` is not in your `PATH`, set `endo.path`.

## Neovim

With [nvim-dap](https://github.com/mfussenegger/nvim-dap), copy
[`editors/neovim/dap.lua`](https://github.com/contour-terminal/endo/blob/master/editors/neovim/dap.lua) to
`~/.config/nvim/after/plugin/dap-endo.lua`. F5 starts and goes on, F10, F11 and F12 step, and `<leader>b` sets a
breakpoint.

## What to launch

| Attribute | Type | Default | Meaning |
|---|---|---|---|
| `program` | string | required | the `.endo` file |
| `args` | list of strings | `[]` | what the program sees as `args` |
| `stopOnEntry` | boolean | `false` | stop before the first line |
| `noDebug` | boolean | `false` | run without stopping anywhere |

## What it can do

- **Breakpoints** on lines, also while the program runs. On a line without code, it goes to the next one that has some.
- **Go on**, step over, into and out of functions, and pause.
- **The stack**, with functions and lines.
- **Variables**: parameters, locals, what a lambda has captured, and the top-level values of the file, with type and
  value. Lists, tuples, records, cases and `ref` open up. A variable that has no value yet is not shown.
- **Stop** ends the program as Ctrl-C does, with the exit code 130. Of a program that stands at a line, neither that
  line nor anything behind it runs, only the cleanup: `finally`, and closing files. If it stands in the cleanup, that
  goes on to its end.
- **The end**: the exit code, and for a failed check its message and place.

What the program prints appears in the debug console. It cannot read anything: its input is empty.

## What it cannot do yet

- Conditions, hit counts and log messages of breakpoints. Such a breakpoint is not set, and the editor says why.
- Breakpoints on functions, and stopping where an error is raised.
- Evaluating expressions, so watches and the input of the debug console give an error.
- Changing a variable.

## Good to know

- A program runs much slower under the debugger.
- A long value is cut after 200 characters, and of a list the first 1000 elements open up.
- A function that ends with a call of another one is replaced by it, so it is missing in the stack.
- While the program waits for a command such as `& sleep 60`, a pause takes effect only behind it.
- Closing the editor ends the program.
- What you type at the prompt cannot be debugged.
