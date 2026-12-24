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
- **Conditions, hit counts and log messages** of breakpoints, see [below](#breakpoints-that-ask).
- **Expressions** in the watches, in the debug console and under the mouse, see [below](#expressions).
- **Go on**, step over, into and out of functions, and pause.
- **The stack**, with functions and lines.
- **Variables**: parameters, locals, what a lambda has captured, and the top-level values of the file, with type and
  value. Lists, tuples, records, cases and `ref` open up. A variable that has no value yet is not shown.
- **Stop** ends the program as Ctrl-C does, with the exit code 130. Of a program that stands at a line, neither that
  line nor anything behind it runs, only the cleanup: `finally`, and closing files. If it stands in the cleanup, that
  goes on to its end.
- **The end**: the exit code, and for a failed check its message and place.

What the program prints appears in the debug console. It cannot read anything: its input is empty.

## Expressions

Where the program stands, you can compute with what is visible there:

<!-- endo-no-check -->
```endo
numbers |> filter (_ > start) |> length
```

An expression can use the variables of the chosen function, the top-level values, functions and types of its file, the
modules that the file imports, and the whole standard library. More than one line is fine.

Computing it never changes the program. So it cannot do everything:

- It must have no [effects](language/effects.md): it cannot print, run a program, read a file or change a variable.
  The debugger refuses such an expression and names the effect.
- It cannot call a function that is in a variable, since nobody knows what that one does.
- It cannot use a `ref` in a larger expression, only look at it: `counter.value` works, `counter.value + 1` does not.
- A failed check, such as an index that is not there, is the answer. The program goes on as if nothing had happened.
- What takes longer than two seconds is given up.

## Breakpoints that ask

| In the editor | What to write | What happens |
|---|---|---|
| Condition | an expression of the type `bool`, such as `n > 10` | the program stops only if it is `true` |
| Hit count | `5`, `>= 5`, `> 5`, `< 5`, `<= 5`, `== 5` or `% 5` | the program stops only at those times; with a condition, only the times count at which that is `true` |
| Log message | a text such as `n is {n}` | the debug console shows it, with the values of the expressions in braces, and the program goes on |

The rules for expressions are valid here, too. If a condition is wrong or fails, the debugger says why, and the program
stops there.

## What it cannot do yet

- Breakpoints on functions, and stopping where an error is raised.
- Changing a variable.

## Good to know

- A program runs much slower under the debugger.
- A long value is cut after 200 characters, and of a list the first 1000 elements open up.
- A function that ends with a call of another one is replaced by it, so it is missing in the stack.
- While the program waits for a command such as `& sleep 60`, a pause takes effect only behind it.
- Closing the editor ends the program.
- What you type at the prompt cannot be debugged.
