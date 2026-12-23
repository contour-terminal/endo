# Commands in the typed tree

For version 3 of [the typed tree](../../internals/typed-tree.md). Agreed by both sessions on 2026-12-23; not implemented yet.
The rules of the language are in the [design](2026-12-22-strict-verified-language-design.md). "(call)" marks a decision
that the design does not make.

## Overview

There is one new expression, `command`. It runs programs and built-in commands that are connected by pipes, and waits for
them. Everything else becomes nodes that exist already, or calls of built-ins.

| Source | In the tree |
|---|---|
| `& a \| b`, a program or a built-in command per stage | one `command` with two stages |
| `\| (f)`, a function stage | no stage: it ends a `command`, and `f` is an ordinary call, see [Function stages](#function-stages) |
| a word, `$"…"`, `(expr)`, the name of a program | an expression of type `str` |
| `...list` | an expression of type `list<str>` |
| `*.cpp` | the form `pattern`, one argument for each match |
| `{a,b}` | an argument for each alternative |
| `~` | a call of `Command.home` |
| `& { A = "1" } cmd` | the form `set` in the `command`; a number or truth value goes through `toText` first |
| `> file`, `2>&1` and so on | the form `redirect` in the stage; the file has to stand on the line of the operator, in quotes if its name starts with `#` or `//` |
| a command as a statement | `match` on the result, with `exitWith` for `Error`, the same as `?` |
| `args` | the built-in value `args`, as in version 1 |
| `let export X = e` | a binding and a call of `Env.set`, as in version 1 |
| `&&`, `\|\|`, `cmd &`, `$?` | not in files |
| `// note` on the line of a command, or on a line of its own further right than the command | a comment, which needs a space behind `//`; `//x`, `//*` and `//` alone are errors, since they could be meant as arguments |

**No generated code runs while a `command` runs.** All operands are evaluated before it, and functions are called after
it. So a port can implement it as one call into its host. **(call: function stages are not nodes, for this reason)**

## The node

| Kind | Form before the children | Children, in order | Marks | Type |
|---|---|---|---|---|
| `command` | `(command mode t` | any number of `set`, at most one `input`, one or more stages | none | `mode` `print`: `result<unit, Error>`; `capture`: `result<str, Error>` |

`Error` is the built-in record `{ code: i64; message: str }`. These forms stand only inside a `command`. They have a range
but no type, and each starts a new line in the text form.

| Form | Before the children | Children, in order | Meaning |
|---|---|---|---|
| variable | `(set "NAME" @range` | one `str` | a variable for the external programs of this `command` |
| input | `(input @range` | one `str` | what the first stage reads |
| external program | `(program @range` | the name (`str`), arguments, redirects | a file name or path |
| built-in command | `(builtinCommand "name" @range` | arguments, redirects | a command in the catalogue |
| pattern | `(pattern @range` | one `str` | an argument for each file that matches, see [Patterns](#patterns) |
| redirect | `(redirect kind @range` | one `str`, or none for `errorsToOutput` | see [Redirects](#redirects) |

**An argument** is an expression or a `pattern`. An expression of type `str` is exactly one argument, also if it is empty.
One of type `list<str>` is one argument for each element, so possibly none. A `pattern` is one argument or more.

**Ranges.** A `command` ranges from the `&` to the end of its last stage, without parentheses around it. If a function
stage divides a pipeline, each further `command` ranges from its first stage to its last. A `set` ranges over
`NAME = value`, a redirect from its operator to its target, an `input` over the function stage in front of it, or over the here operator and its word.

**`uses`** has a new entry for each built-in command that occurs, `(command "name")`. These entries form a new last group,
after the imports, sorted by name. `Error` is listed as a type whenever a `command` occurs.

### Example 1: a statement with a pattern

`add.endo`:

<!-- endo-no-check -->
```endo
uses process
& git add --verbose *.cpp
```

```
(tree 3 "add.endo" script
  (types
    (0 unit)
    (1 (named "builtin" "Error"))
    (2 (result 0 1))
    (3 str)
    (4 i64))
  (uses
    (record "builtin" "Error" 0
      (field "code" 4)
      (field "message" 3)))
  (main (notChecked) (cleanup)
    (match 0 @2:1-2:26
      (command print 2 @2:1-2:26
        (program @2:3-2:26
          (string "git" 3 @2:3-2:6)
          (string "add" 3 @2:7-2:10)
          (string "--verbose" 3 @2:11-2:20)
          (pattern @2:21-2:26
            (string "*.cpp" 3 @2:21-2:26))))
      (arm
        (case "Ok" 2 @2:1-2:26
          (bind 0 "" 0 @2:1-2:26))
        (local 0 0 @2:1-2:26))
      (arm
        (case "Error" 2 @2:1-2:26
          (bind 1 "" 1 @2:1-2:26))
        (exitWith function 0 @2:1-2:26
          (case "Error" 2 @2:1-2:26
            (local 1 1 @2:1-2:26)))))))
```

## Words

The checker turns each word into arguments.

| Source | In the tree |
|---|---|
| `abc`, `"a b"`, `a"b c"` | one `string`; text parts that touch are joined |
| `--x=$"{y}"z` | `concat` and `toText`, as for `$"…"` |
| `(expr)` | the expression. Its type is `str`, `bool` or a number type; the last two go through `toText`, as in `let export`. Any other type is an error. **(call)** |
| `...xs` | the expression, of type `list<str>`. Another element type is an error. **(call)** |
| `~`, `~bob`, `~/x` | `Command.home ""`, `Command.home "bob"`, `concat (Command.home "") "/x"` |
| `*.cpp` | `pattern` with `"*.cpp"` |
| `"a*b"/*.c` | `pattern` with the text `a\*b/*.c` |
| `$"{d}"/*.c` | `pattern` with `concat (Command.quote d) "/*.c"`; the same for the result of `Command.home` |
| `f{1,2}` | two arguments, `f1` and `f2` |
| `*.{c,h}` | two arguments, `pattern` with `"*.c"` and `pattern` with `"*.h"` |

- **Braces** are expanded by the checker, from left to right. `{a..b}` takes two integers or two letters; anything else with
  `..` is an error, and so is an argument that becomes more than 10,000 words. If an end is written with zeros in front,
  all numbers get that width: `{08..10}` is `08`, `09`, `10`. **(call)**
- **Braces in a word with a hole:** the value of the hole is bound once, by a `let` in a `block` around the `command`. All
  other operands of the `command` that are not constant are then bound in the same way, so that the order of evaluation
  stays. **(call: the second sentence)**
- **The name of a program** is always one `str`. If it is computed, as in `& $"{dir}/tool" x`, it is always an external
  program, also if its value is `grep`. A bare name is a `builtinCommand` if the catalogue has a command of that name,
  otherwise a `program`.

These built-ins are new in the catalogue. **(call: all)**

| Built-in | Meaning |
|---|---|
| `Command.quote : str -> str` | Puts `\` in front of `*`, `?`, `[`, `]` and `\`. |
| `Command.home : str -> str uses env` | The home directory of a user; `""` is the current one, taken from `HOME`, on Windows from `USERPROFILE`. If there is none: `~` and the name, never the empty string. |
| `Command.endLine : str -> str` | Adds a line feed, unless the text is empty or ends with one. |

### Patterns

- `*`, `?` and `[…]` work in every part of the path and do not match a `.` at the start of a name. `**` matches any number of
  directories, except those whose name starts with `.`, and follows no symbolic links. `\` makes the next character ordinary. **(call)**
- Only a part of the path that is exactly `**` is recursive; one of three stars or more means the same as `*`. The checker
  writes `**` only if the source has it in one piece and without quotes: `*{*,b}` becomes `*` and `*b`, and in
  `*$"{x}"*` the last star becomes `***`, so that an empty `x` does not make `**` of it.
- `[!…]` matches every character that is not in the set. `[^…]` means the same to a reader of the tree; the checker writes
  `[!…]`. Classes such as `[[:alpha:]]` do not exist and are an error of the checker. A `]` directly behind `[` or `[!` belongs to the set, as in POSIX.
  A `[` without a `]` that closes it is an ordinary character. A range such as `[a-z]` goes by code point on every system.
- Not a valid pattern: a reversed range such as `[9-0]`, since `& rm [!9-0]*` would take every file; on Windows also a drive
  behind the first part, as in `a/D:/*`. Nothing starts, and the result is an `Error` with code 1. **(call)**
- `/` separates directories on every system. On Windows too, `\` in front of `*` makes it ordinary, so `src\*.c` matches
  nothing; the message then says to write `/`.
- A pattern with the code point 0 matches nothing.
- The arguments are the paths that match, each once, sorted by bytes. Names that are not UTF-8 reach the command unchanged. **(call)**
- If a pattern matches nothing, or a directory that it has to search cannot be read, nothing starts. The result is an
  `Error` with code 1, such as `no file matches '*.tmp'`. **(call: a pattern passed on as text is a failure that looks like an
  ordinary argument; `fish` and `zsh` do the same)** To pass the text itself, quote it.
- A match that starts with `-` is passed as `./-name`, so that a file name never becomes an option. **(call)**

## What running a `command` does

| Step | Action | If it fails |
|---|---|---|
| 1 | Evaluate all children in the order listed. | as for any expression |
| 2 | Write out what `print` and `println` have buffered. | |
| 3 | Expand all patterns, in the order listed. | Nothing starts. `Error` 1 of the first that fails. |
| 4 | Look for the code point 0 in arguments, names of programs, values of `set` and targets of redirects. If there is one: `Error` 126. Then find all external programs, as `which` does. If a `set` names `PATH`, its value counts. | Nothing starts. The `Error` of the last program that fails here: 127 if it is not found, 126 if the file exists but may not be executed. A `.endo` file needs no such permission. |
| 5 | Open the files of all redirects, in the order listed. | Nothing starts. `Error` 126, for the first file that fails. Files opened before stay as they are, possibly emptied. |
| 6 | Connect the stages and start all of them. They run at the same time. | A stage that cannot start counts as failed with 126. The others run on. |
| 7 | Wait until every stage has ended. For `capture`, also read the output to its end. | |
| 8 | Handle Ctrl-C, see [below](#ctrl-c-and-cleanup). | |
| 9 | Build the result. | see [Failure](#failure) |

That nothing starts if step 3, 4 or 5 fails is a **(call)**: a pipeline that cannot work should have no effects.

- **Where stages run.** A `program` is a process of its own. A `builtinCommand` runs inside Endo, at the same time as the
  other stages; it does not wait for the whole output of the stage before it, unless it has to, as `sort` does. The host may give each a thread or a process of its own.
- **Pipes** carry bytes, unchanged and not decoded. Each has a limited buffer, and a stage that writes to a full one waits.
- **Input.** The first stage reads the `input` if there is one, otherwise the standard input of Endo. The `input` is
  written as UTF-8. If the stage stops reading, the rest is dropped without an error.
- **Output.** The last stage writes to the standard output of Endo (`print`) or into the result (`capture`). Errors of all
  stages go to the standard error of Endo, also with `capture`.
- **Variables** are added to the inherited environment of every `program`, and of the program that the built-in command
  `timeout` starts. Other built-in commands do not see them. Names may differ only in case; on Windows the last of them counts. Endo's own environment does not change.
- **Arguments** reach a program exactly as they are. One with the code point 0 cannot, see step 4. **(call)**
- **Endo scripts.** A `program` whose file name ends with `.endo` runs as `endo file arguments`, in a process of its own.
  **(call: Windows cannot start it
  otherwise, and `cd`, variables and Ctrl-C of the two scripts stay apart; the price is a start of Endo for each)**

### Captured output

1. If a stage failed, the result is its `Error`, and the output is dropped.
2. If the output is not valid UTF-8, the result is an `Error` with code 1, whose message gives the position of the first
   wrong byte. **(call: the catalogue's rule for functions that return a `result`)**
3. Otherwise one line break at the end is removed, `\n` or `\r\n`, and the result is `Ok` with the rest. Today's shell
   removes all of them.

If the output is larger than a `str` can be, or than the memory allows, all stages are ended, and the program ends as "out
of memory", as with `concat`.

### Redirects

| Source | In the tree | Meaning |
|---|---|---|
| `< f` | `input` | reads from the file |
| `> f` | `output` | output into the file, which is emptied first |
| `>> f` | `appendOutput` | output to the end of the file |
| `2> f` | `errors` | errors into the file, which is emptied first |
| `2>> f` | `appendErrors` | errors to the end of the file |
| `2>&1` | `errorsToOutput` | errors to where the output goes at this point |
| `&> f` | `output`, then `errorsToOutput` | both with the range of the source |
| `&>> f` | `appendOutput`, then `errorsToOutput` | the same |

- They apply in the order listed, on top of the pipes. So `> f 2>&1` sends both into the file, and `2>&1 > f` sends errors
  to where the output went before.
- They are listed after all arguments, also if the source has them in between. **(call)**
- A redirect wins over the pipe. After `a > f | b`, `b` reads empty input.
- Opening a named pipe waits for its other side, which cannot be a stage of the same `command`, since all files are opened
  before anything starts. Ctrl-C ends the waiting.
- The target is one `str`. A target with patterns or braces is an error of the checker. **(call)**

### Example 2: variables, redirects and a built-in command

`build.endo`:

<!-- endo-no-check -->
```endo
let build (dir: str) = & { LANG = "C" } make -C (dir) 2>&1 | head -n 5 > ~/build.log
```

The command is the last line of a function, so its result is the function's result, and there is no `match`.

```
(tree 3 "build.endo" script
  (types
    (0 str)
    (1 unit)
    (2 (named "builtin" "Error"))
    (3 (result 1 2))
    (4 (fun 0 3))
    (5 i64)
    (6 (fun 0 0))
    (7 (fun 0 6)))
  (uses
    (record "builtin" "Error" 0
      (field "code" 5)
      (field "message" 0))
    (builtin "Command.home" (type 6) (arity 1) (generics))
    (builtin "concat" (type 7) (arity 2) (generics))
    (command "head"))
  (function 0 "build" (type 4) (arity 1) (generics) (params (0 "dir" 0)) (captures) (notChecked)
    (command print 3 @1:24-1:85
      (set "LANG" @1:28-1:38
        (string "C" 0 @1:35-1:38))
      (program @1:41-1:59
        (string "make" 0 @1:41-1:45)
        (string "-C" 0 @1:46-1:48)
        (local 0 0 @1:50-1:53)
        (redirect errorsToOutput @1:55-1:59))
      (builtinCommand "head" @1:62-1:85
        (string "-n" 0 @1:67-1:69)
        (string "5" 0 @1:70-1:71)
        (redirect output @1:72-1:85
          (callDirect (builtin "concat") 0 @1:74-1:85 (typeArgs)
            (callDirect (builtin "Command.home") 0 @1:74-1:85 (typeArgs)
              (string "" 0 @1:74-1:85))
            (string "/build.log" 0 @1:74-1:85))))))
  (main (notChecked) (cleanup)))
```

## Function stages

A function stage divides the pipeline. The stages before it are a `command` with `capture`. If that gives `Ok`, the function
is called with the text. If it gives `Error`, the function and all later stages do not run. **(call: the function would work
on half a text)**

| The function stage is | What follows in the `Ok` arm |
|---|---|
| in the middle | the function returns `str`; the next `command` has `(input` with `Command.endLine` of it |
| last, captured | `Ok` of the function's value |
| last, printed, returns `unit` | `Ok` of the call |
| last, printed, returns `str` | `Ok` of `print` of `Command.endLine` of it |
| last, printed, returns anything else | an error of the checker **(call)** |

- The function gets the text as `capture` gives it, without one line break at the end. `Command.endLine` gives it back,
  because commands work on lines. The call has the range of the function stage. **(call)**
- If two function stages follow each other, there is no `command` between them, and the second one gets the value of the
  first unchanged, without `Command.endLine`.
- The function expression is evaluated when its turn comes, after the stages before it. **(call)**
- If a function stage divides a command with variables, each value is first bound by a `let`, so that it is evaluated once,
  before anything starts. Constants need no `let` and stay in place. Every `command` of the pipeline gets all of the `set` forms.

`& cat a.txt | (toUpper) | sort` has these parts, without types and ranges:

```
(match
  (command capture (builtinCommand "cat" (string "a.txt")))
  (arm
    (case "Ok" (bind 0 ""))
    (command print
      (input
        (callDirect (builtin "Command.endLine")
          (callDirect (builtin "toUpper") (local 0))))
      (builtinCommand "sort")))
  (arm
    (case "Error" (bind 1 ""))
    (case "Error" (local 1))))
```

### Example 3: capture, a list of arguments and a function

`recent.endo`:

<!-- endo-no-check -->
```endo
let recent ...args = (& git log ...args | (lines))
```

```
(tree 3 "recent.endo" script
  (types
    (0 str)
    (1 (list 0))
    (2 (named "builtin" "Error"))
    (3 (result 1 2))
    (4 (fun 1 3))
    (5 (result 0 2))
    (6 i64)
    (7 (fun 0 1)))
  (uses
    (record "builtin" "Error" 0
      (field "code" 6)
      (field "message" 0))
    (builtin "lines" (type 7) (arity 1) (generics)))
  (function 0 "recent" (type 4) (arity 1) (generics) (params (0 "args" 1)) (captures) (notChecked)
    (match 3 @1:23-1:50
      (command capture 5 @1:23-1:40
        (program @1:25-1:40
          (string "git" 0 @1:25-1:28)
          (string "log" 0 @1:29-1:32)
          (local 0 1 @1:36-1:40)))
      (arm
        (case "Ok" 5 @1:23-1:50
          (bind 1 "" 0 @1:23-1:50))
        (case "Ok" 3 @1:23-1:50
          (callDirect (builtin "lines") 1 @1:44-1:49 (typeArgs)
            (local 1 0 @1:23-1:50))))
      (arm
        (case "Error" 5 @1:23-1:50
          (bind 2 "" 2 @1:23-1:50))
        (case "Error" 3 @1:23-1:50
          (local 2 2 @1:23-1:50)))))
  (main (notChecked) (cleanup)))
```

## Failure

A `command` gives `Ok` if no stage failed. Otherwise it gives the `Error` of the last failed stage in the order of the
pipeline, whichever ended first.

| A stage | `code` | `message`, for example **(call: the wording)** |
|---|---|---|
| has a pattern that matches nothing | 1 | `no file matches '*.tmp'` |
| ends with exit code 0 | not failed | |
| ends with another exit code | that code, on Windows as a number without a sign, such as 3221225786 | `'git' failed with exit code 128` |
| is ended by signal *n* | 128 + *n* | `'git' was ended by signal 15` |
| is a program that is not found | 127 | `'gti' was not found` |
| cannot start, or its file cannot be opened | 126 | `cannot open 'out.txt': permission denied` |
| ends because the next stage stopped reading | not failed | |

**Stopped reading (call).** A stage that is not the last, and whose output or errors still go into the pipe, has not failed if

- it is a built-in command whose writing failed because the pipe was closed;
- on Unix, signal 13 (`SIGPIPE`) ended it, or its exit code is 141, which a shell in between makes of that. The port must
  start programs with the default action for `SIGPIPE`;
- on Windows, which has no such signal, the next stage ended before it, whatever its exit code. Otherwise `git log | head`
  would fail there. The price: a real failure in the same case goes unnoticed.

A built-in command that cannot write for another reason, such as a full disk, has failed: with its own exit code, or 1 if that
is 0, and the message `'cat' could not write its output`.

With `print`, a built-in command as the last stage has not failed either if nobody reads the standard output of Endo any
more, as in `endo x.endo | head`. It stops quietly, as `println` does.

**Where the `Error` goes.** The checker writes it out; the port has nothing to add.

| The command stands | In the tree |
|---|---|
| as a statement in a function | `match` with `exitWith function`; the function returns a `result` with `Error` |
| as a statement in the body of `try` | `match` with `exitWith (try k)` |
| as a statement in `main` | `match` with `exitWith function` |
| as the last line of a function | the result itself, with mode `print` |
| in parentheses, as the value of a `let` or as an argument | the result itself, with mode `capture` |

**A script's exit code (call).** Version 1 ends a script with exit code 1 on every `exitWith function` in `main`. In version 3,
if the value is an `Error` that holds the built-in record `Error`, the exit code is its `code`; a `code` of 0 gives 1, and one
outside of 0 to 255 gives 255. This holds for `& cmd` and for `(& cmd)?`,
since the rule depends only on the type. The program prints
`add.endo:2:1: 'git' failed with exit code 128` to standard error: file and start of the `exitWith`, then the `message`.

**Exit codes that are an answer.** `grep` gives 1 for "nothing found". The tree needs nothing for that, since a `result` can
be matched. `&&` and `||` are for the prompt only; when the prompt uses the tree, they become a `match` as well.

<!-- endo-no-check -->
```endo
let hasTodo (path: str): result<bool, Error> =
    match (& grep -q TODO (path)) with
    | Ok _ -> Ok true
    | Error e when e.code == 1 -> Ok false
    | Error e -> Error e
```

### Example 4: an exported variable

`version.endo`:

<!-- endo-no-check -->
```endo
uses process, env
let export VERSION = (& git describe)?
```

```
(tree 3 "version.endo" script
  (types
    (0 str)
    (1 unit)
    (2 (named "builtin" "Error"))
    (3 (result 0 2))
    (4 i64)
    (5 (fun 0 1))
    (6 (fun 0 5)))
  (uses
    (record "builtin" "Error" 0
      (field "code" 4)
      (field "message" 0))
    (builtin "Env.set" (type 6) (arity 2) (generics)))
  (value 0 "VERSION" (type 0) (generics))
  (main (notChecked) (cleanup)
    (initTopLevel 0 1 @2:1-2:39
      (match 0 @2:22-2:39
        (command capture 3 @2:23-2:37
          (program @2:25-2:37
            (string "git" 0 @2:25-2:28)
            (string "describe" 0 @2:29-2:37)))
        (arm
          (case "Ok" 3 @2:22-2:39
            (bind 0 "" 0 @2:22-2:39))
          (local 0 0 @2:22-2:39))
        (arm
          (case "Error" 3 @2:22-2:39
            (bind 1 "" 2 @2:22-2:39))
          (exitWith function 0 @2:22-2:39
            (case "Error" 3 @2:22-2:39
              (local 1 2 @2:22-2:39))))))
    (callDirect (builtin "Env.set") 1 @2:1-2:39 (typeArgs)
      (string "VERSION" 0 @2:1-2:39)
      (topLevel 0 0 @2:1-2:39 (typeArgs)))))
```

## Built-ins that change the process

| Source | In files |
|---|---|
| `& cd dir` | a `builtinCommand`. It changes the working directory of the running Endo process, for everything after it, also after the function returns. It must be the only stage of its pipeline, otherwise it is an error of the checker. **(call: it would run beside stages that use the directory)** |
| `let export X = e` | a call of `Env.set`. Programs started later inherit the variable. |
| `& exit`, `& export`, `& set`, `& unset`, `& source`, `& bind`, `& history`, `& dirconfig` | errors of the checker, with what to write instead where there is something **(call)** |
| `& set-user-var NAME VALUE` | a `builtinCommand`. It only writes to the terminal, and does nothing if the output is none. |
| `& read` | a `builtinCommand` that passes on one line of its input and takes no more than this line, so the next `& read` gets the next one. Names of variables behind it are an error. **(call)** |
| `& jobs`, `& fg`, `& bg`, `& wait` | errors of the checker: only the prompt has jobs |

A script changes only its own process. In a session file the process is the shell, so the changes stay.

**Background jobs.** Files cannot start any: the parser rejects `cmd &`. A program may leave processes behind; Endo does not
wait for them, except that `capture` reads until all of them have closed the output, as in every shell. Nodes for jobs come
with the prompt.

## Ctrl-C and cleanup

A script started from a terminal, its programs and Endo itself stay in one process group, so Ctrl-C reaches all of them.
**(call)** While a `command` runs:

1. Endo only notes the Ctrl-C and goes on waiting. Built-in commands stop soon, with exit code 130.
2. When all stages have ended, Ctrl-C stops the script if a stage was ended by it: by signal 2, with exit code 130, or on
   Windows with exit code `0xC000013A`.
3. Otherwise, if the `command` has an external program, the programs handled it themselves, as an editor does. The note is deleted, and the result is built as usual.
   **(call: as `bash` does)**
   Only built-in commands: Ctrl-C always stops the script, also if they ended with 0 before they noticed it.
4. If all stages have ended and `capture` still waits, because a process left behind holds the output open, a Ctrl-C ends
   the waiting and stops the script. Rule 3 does not apply then.

Stopping works as in version 1: cleanup and `finally` run, and `tryWith` does not catch it. The exit code is then 130.
**(call)** A `command` in a cleanup part starts normally after a Ctrl-C. A further Ctrl-C while it runs counts as one during
cleanup: the first prints a warning, the next abandons cleanup.

How a pipeline that runs inside the interactive shell gets the terminal, and what Ctrl-Z does there, is left to the design of
the prompt.

## What the checker guarantees

The port need not check any of this again. The validator checks the rows marked "yes"; the tree does not show the others.

| Guarantee | Validator |
|---|---|
| The mode and the type of a `command` match, and `Error` is the one of module `builtin`. | yes |
| The children of a `command` are `set`, `input`, stages, in this order, with one stage or more. | yes |
| The name in a `set` matches `[A-Za-z_][A-Za-z0-9_]*` and occurs once in its `command`. | yes |
| `set`, `input`, targets of redirects and names of programs have type `str`; an argument is a `pattern` or has type `str` or `list<str>`. | yes |
| A `pattern` stands only among arguments, and its child has type `str`. | yes |
| Redirects stand after the arguments; only `errorsToOutput` has no child. | yes |
| Each `builtinCommand` is listed under `uses`. | yes |
| No `command` stands in the body of a `lazy` or `seq`, or in the top-level code of a module, except inside a lambda. | yes |
| `cd` is the only stage of its pipeline. | no |
| A pipeline with a `set` has a `program` or `timeout` in it. | no |
| Every `result` of a statement is handled, and every name is in the catalogue. | no |
| Effects are declared. They are not in the tree. | no |

What depends on the system stays with the port: files, programs, exit codes, UTF-8. No failure of a `command` is a failed
check, and it has no marks.

## Version 3

New: the kind `command`; the forms `set`, `input`, `program`, `builtinCommand`, `pattern` and `redirect`; the entry
`(command "name")` as the last group of `uses`; the exit code and message of a script that ends with the built-in `Error`; the
three built-ins `Command.…`; the list of built-in commands in the catalogue, each with its effects.

Unchanged: all other nodes, `exitWith` and `tryWith`, `args`, `exec`, the marks, the numbering, the layout. A tree of version 2
that ends no script with the built-in `Error` means the same in version 3.

## Open question

**For plan 1.2: what if the value in `& rm (file)` is `-rf`?** Recommendation: pass values unchanged, since they may be
meant as options, make all built-in commands accept `--`, and let `endo check` warn about a value or `...list` without a `--`
before it for built-in commands that write or delete files.
