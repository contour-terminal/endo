# Endo Language FAQ

## Why does my script not start, "since it is not proven"?

`endo FILE` runs a script only if Endo can prove that nothing in it goes wrong: no division by zero, no wrong index, no
number that gets too large, no broken contract, no loop without an end. The message names the place, and often an example.

- Often the proof is right: the case can happen. Handle it with an `if` or a `match`, or say with `requires` what a
  function needs.
- If it cannot happen, help with [a step in between](language/contracts.md#when-a-proof-is-missing).
- To run it anyway, write `without proof` at the top of the file, or start it with `endo --unproven FILE`. It then stops
  at the place where something goes wrong.

[Safety](safety.md) has the whole picture. The prompt needs no proofs.

---

## What is the difference between `|` and `|>`?

This is one of the most common questions for newcomers to Endo. Both operators use the
"pipe" metaphor, but they work at fundamentally different levels.

### `|` — Shell Pipe (Process-level)

The shell pipe connects the **stdout** of one external process to the **stdin** of the next.
It operates on streams of bytes (text) flowing between OS processes.

```endo-prompt
# Each segment is a separate OS process.
# stdout of `ps aux` feeds into stdin of `grep`, then into `wc`.
ps aux | grep nginx | wc -l
```

In a file it is written with a `&` in front of the first command: `& ps aux | grep nginx | wc -l`.

This is identical to how pipes work in Bash, Zsh, or any POSIX shell.

### `|>` — Forward Pipe (Value-level)

The forward pipe takes the **result value** of the left-hand side and passes it as the
**last argument** to the function on the right-hand side. No processes are spawned; this
is pure in-memory function application.

```endo
uses console

// 5 is passed as the argument to `double`.
// Equivalent to: double 5
let double (x: bigint) = x * 2
let result = 5 |> double
println result
# => 10
```

Chaining multiple `|>` composes a series of function calls:

```endo
uses console

let double (x: bigint) = x * 2
let inc (x: bigint) = x + 1
println (5 |> double |> inc)
# => 11
// Equivalent to: inc (double 5)
```

### Side-by-side comparison

| Aspect | `\|` (Shell Pipe) | `\|>` (Forward Pipe) |
|--------|-------------------|----------------------|
| **Operates on** | OS processes (bytes/text) | Values (i64, str, list, ...) |
| **Data flow** | stdout &rarr; stdin | value &rarr; last function argument |
| **Runtime cost** | Spawns processes, creates OS pipes | Direct function call (no overhead) |
| **Return value** | A `result`, with the exit code on failure | Return value of last function |
| **Background** | Supports trailing `&` | Not applicable |
| **Context** | Commands | Expressions |

### When to use which?

| Task | Operator | Example |
|------|----------|---------|
| Run external commands | `\|` | `cat log.txt \| grep ERROR \| wc -l` |
| Transform data with functions | `\|>` | `[1; 2; 3] \|> map (fun x -> x * 2)` |
| Pipe to print/println | `\|>` | `42 \|> println` |
| Chain shell tools | `\|` | `find . -name "*.md" \| sort \| head -5` |
| Partial application in a chain | `\|>` | `5 \|> add 10` (equivalent to `add 10 5`) |

### Mixing `|` and `|>` in a single pipeline

Both can stand in the same expression. A shell pipe produces text, and a forward pipe
transforms it with functions:

```endo-prompt
# Start with a command, then switch to functional processing.
ls -la
| (lines)                                   # function stage: split stdout into lines
|> filter (fun l -> contains ".rs" l)       # forward pipe: keep Rust files
|> length                                   # forward pipe: count them
|> fun n -> println $"Found {n} Rust files" # forward pipe: display result
```

Reading this top to bottom:

1. `ls -la` runs the external command.
2. `| (lines)` pipes its stdout through the `lines` function, producing a `list<str>`. A function
   as a stage is written in parentheses; a bare name after `|` is always a command.
3. `|> filter (...)` applies a function to keep only matching entries.
4. `|> length` counts the remaining entries.
5. `|> fun n -> ...` receives the count and prints a message.

The boundary between `|` and `|>` is where text becomes structured data. Once you cross
that boundary, you work with typed values instead of raw text.

---

## Can I use lambdas in a `|>` pipeline?

Yes. Wrap the lambda in parentheses or place it at the end:

```endo
uses console

// Parenthesized lambda
let result = 5 |> (fun (x: bigint) -> x * 2)
println result
# => 10

// Lambda at the end of a chain
[1; 2; 3]
|> map (fun (x: bigint) -> x * 2)
|> (fun xs -> println xs)
# => [2; 4; 6]
```

---

## How does `|>` handle partial application?

When you write `value |> func arg1 arg2`, the piped value is inserted as the **last**
argument. This works naturally with curried functions:

```endo
uses console

let add (x: bigint) (y: bigint) = x + y

// These are equivalent:
println (5 |> add 10)
println (add 10 5)
# => 15
# => 15
```

This convention matches F# and makes pipelines read left-to-right:

```endo
uses console

let add (x: bigint) (y: bigint) = x + y
let multiply (x: bigint) (y: bigint) = x * y

println (10
    |> add 5          // add 5 10 = 15
    |> multiply 2)    // multiply 2 15 = 30
# => 30
```

---

## What is the `>>` operator?

The `>>` (forward composition) operator composes two functions into a new function,
without applying any value yet. Compare:

```endo
uses console

let double (x: bigint) = x * 2
let inc (x: bigint) = x + 1

// |> applies a value through a chain of functions (eager)
println (5 |> double |> inc)
# => 11

// >> creates a NEW function that is the composition (lazy)
let doubleAndInc = double >> inc
println (doubleAndInc 5)
# => 11
```

Use `|>` when you have a value and want to transform it now.
Use `>>` when you want to build a reusable transformation to apply later.

---

## Does `|` capture output when used in a `let` binding?

When a command (or pipeline) is used as a value, in parentheses, its stdout is captured. The
value is a `result<str, Error>`: `Error` if the command failed.

```endo
uses process, console, fs.read

// Statement: output goes to the terminal
& ls -la

// Value: output is captured
let files = (& ls -la)?
let count = (& wc -l < README.md)?
println count
```

The `&` prefix runs a command in a file. At the prompt it is needed where a command is a value.

---

## What is the difference between `& command` and `$(command)`?

`$(command)` is syntax of the prompt. Files have `(& command)` only.

| | `(& command)` | `$(command)` at the prompt |
|---|---|---|
| Where | files and prompt | prompt only; an error in files |
| Value | `result<str, Error>` | `str` |
| A failed command | is an `Error` value | the same as `(& command)?` |
| As a whole word of a command | one argument | one argument for each word of the output |

```endo
uses process, console

let user = (& whoami)?
let host = (& hostname)?
println $"{user}@{host}"
```

```endo-prompt
let greeting = $(whoami) + "@" + $(hostname)
echo "Hello $(whoami)"
```

---

## Can shell pipes run in the background?

Yes, at the prompt. Append `&` to run the entire shell pipeline in the background:

```endo-prompt
long_running_command | processor | output_handler &
```

This is not available for `|>` forward pipes, since those are synchronous function calls.

---

## How do I filter or transform shell command output with F# functions?

This is one of Endo's core design goals: let shell commands produce data and let
functional code process it. There are three ways.

### 1: Capture and process as a string

In parentheses, a command gives its output as a `result<str, Error>`:

```endo
uses process, console

let shout (s: str) = s + "!!!"
let result = (& whoami)? |> shout
println result                       // "alice!!!"
```

### 2: Split into lines, filter and map

`lines` converts a text into a `list<str>`:

```endo
uses process, console

(& ps -a)?
|> lines                                        // str -> list<str>
|> filter (fun l -> contains "docker" l)        // keep lines mentioning docker
|> map (fun l -> trim l |> split " " |> head)   // the first column, an option
|> each println
```

You can also write the filter as a named function and reuse it:

```endo
uses process, console

let mentionsDocker (line: str) = contains "docker" line

(& docker ps -a)? |> lines |> filter mentionsDocker |> each println
```

Or use a lambda for a one-off filter:

```endo
uses process, console

(& docker ps -a)?
|> lines
|> filter (fun l -> contains "Up" l)        // only running containers
|> length                                   // count them
|> (fun n -> println $"Running containers: {n}")
```

`contains needle text` asks whether the first text occurs in the second.

### 3: Typed records

`ps` and `ls` are functions that return records, so there is nothing to parse:

```endo
uses console, env

ps ()
|> filter (fun p -> contains "docker" p.command)
|> map _.pid
|> each println
```

The output of other commands, such as `docker ps`, is not parsed into records for now. See
[Structured Output](shell/structured-output.md).

---

## Windows-Specific Questions

### Why doesn't Ctrl+Z suspend the shell on Windows?

On POSIX systems, Ctrl+Z sends the `SIGTSTP` signal to the foreground process group, which
suspends it and returns control to the parent shell. Windows has no equivalent mechanism:

- There is no `SIGTSTP` signal.
- There are no POSIX-style process groups.
- There is no `tcsetpgrp()` to transfer terminal foreground control.

As a result, pressing Ctrl+Z in Endo on Windows has no effect on the shell itself.

**What still works on Windows:**

- **Ctrl+C** interrupts the foreground child process.
- **bg**, **fg**, and **jobs** manage child processes normally.
- Child processes can be suspended and resumed using Endo's built-in job control, which
  uses `SuspendThread` / `ResumeThread` under the hood.

**Workaround:** Use multiple terminal tabs or windows instead of suspending and resuming
the shell.

See [Platform Differences](shell/platform-differences.md#shell-suspension-ctrlz) for the
full explanation.

---

### How does signal handling work on Windows?

Windows does not have POSIX signals (`SIGCHLD`, `SIGTSTP`, `SIGCONT`, etc.). Endo maps
each signal to its closest Windows API equivalent:

| Action | POSIX | Windows |
|--------|-------|---------|
| Interrupt a process | `SIGINT` | `GenerateConsoleCtrlEvent(CTRL_C_EVENT)` |
| Terminate a process | `SIGTERM` / `SIGKILL` | `TerminateProcess()` |
| Suspend a process | `SIGTSTP` | `SuspendThread()` on all threads |
| Resume a process | `SIGCONT` | `ResumeThread()` on all threads |
| Detect child exit | `SIGCHLD` | `WaitForSingleObject()` polling |

This translation layer is built into Endo's platform abstraction, so shell commands like
`bg`, `fg`, and pipeline management work the same way on both platforms.

See [Platform Differences](shell/platform-differences.md#signal-handling) for details.

---

### Are there any Windows-specific limitations?

Most Endo features work identically on Linux, macOS, and Windows. The known differences
are:

1. **Ctrl+Z does not suspend the shell** -- only child processes can be suspended.
2. **Process substitution (`<(cmd)`, `>(cmd)`) is not available for now** -- on no platform.
3. **`~username` expansion uses a heuristic** -- on POSIX, user home directories are
   looked up via `getpwnam()`. On Windows, Endo derives the path from the `USERPROFILE`
   parent directory and checks if `C:\Users\<username>` exists.
4. **Environment variable names are case-insensitive** on Windows, matching native Windows
   behavior (`$PATH` and `$Path` refer to the same variable).

See [Platform Differences](shell/platform-differences.md) for the complete comparison.

---

### Does process substitution work?

Not for now, on any platform. `<(command)` and `>(command)` are errors that say so. It may come
later.

As a workaround, capture command output into a file:

```endo-prompt
# Instead of: diff <(ls dir1) <(ls dir2)
ls dir1 > /tmp/list1.txt
ls dir2 > /tmp/list2.txt
diff /tmp/list1.txt /tmp/list2.txt
```
