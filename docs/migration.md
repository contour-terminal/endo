---
title: Moving to the New Language
description: What changed in init.endo, scripts and at the prompt with version 0.3.0 of Endo.
---

# Moving to the New Language

Since version 0.3.0, Endo has a stricter language. Types are checked before anything runs, and a
file states what it does to the world outside. The prompt keeps the syntax of a shell.

There is no converter. When Endo finds something old in a file, the message names the line and what
to write instead. This page lists the changes in one place.

## Staying with the old language

The last state with the old language is the branch `release/0.2`. There is no package of it, so build it from
source; what that needs is in the file `docs/getting-started.md` of the branch:

```bash
git clone --branch release/0.2 https://github.com/contour-terminal/endo.git
cd endo
cmake --preset clang-release
cmake --build --preset clang-release
```

Both read the same files, and a file that you have changed for the new language does not run with the old one.
So copy `~/.config/endo` aside before you change anything in it.

## Do this first

1. Correct `~/.config/endo/init.endo`, see [below](#initendo). Run `endo check ~/.config/endo/init.endo` until it finds
   nothing more. It shows the messages without starting a new shell, and runs nothing.
2. Read [At the prompt](#at-the-prompt). Most of what you type stays the same.
3. Look for [three changes that give no error](#same-text-another-result) in your files.
4. Check your completers in `~/.config/endo/completers/` and your scripts with `endo check FILE`, too.
5. Correct each `.local-env.endo`, and allow it once again with `dirconfig allow`.

## init.endo

A mistake in `init.endo` does not keep the shell from starting. Endo prints the file, the line and, for most mistakes,
what to write instead. It leaves out the faulty statement and the statements that use names from it. All others run.
`endo --no-profile` starts without the file.

If you use an old name several times, the message shows only the first place. The next one follows once you have
corrected that.

A directory configuration, a completer or a file that you `source` does not run at all if it has a mistake.

Before:

<!-- before -->
<!-- endo-no-check -->
```endo
shell_prompt_preset <- "endo-signature"
shell_prompt_layout <- "two-line"
shell_prompt_indicator <- ">"

let ll ...args = & exa -l ...args

export EDITOR=nvim
let export PATH = $"/usr/local/bin:{(env 'PATH')?}"

bind ctrl+y yank
```

After:

<!-- strict: stand-in -->
<!-- endo-no-check -->
```endo
uses state, env

Prompt.preset <- Prompt.Preset.EndoSignature
Prompt.layout <- Prompt.Layout.TwoLine
Prompt.indicator <- fun () -> "> "

let ll ...args = & exa -l ...args

let export EDITOR = "nvim"
let export PATH = $"/usr/local/bin:{env "PATH" ?| ""}"

(Shell.bind "ctrl+y" "yank")?
```

What is different:

- The first line names the [effects](#effects) of the file.
- Properties of the shell have new names and types, see the next section.
- `export NAME=value` is syntax of the prompt. A file uses `let export NAME = value`.
- Commands of the prompt, such as `bind`, are functions with typed arguments in a file.
- Aliases stay as they are. `let passthrough` is gone; leave out the word `passthrough`.
- **A command that fails ends the file.** Before, the next line ran. Endo says at which line `init.endo` stopped and
  which lines did not run. To go on after a failure, write `ignore (& cmd)`. Put aliases in front of what can fail.
- `exit` is an error. To skip a part of the file, put that part into an `if`.
- `umask`, `ulimit`, `alias` and other commands that change a shell are errors, also with `&`. As programs they would
  change nothing.
- `"welcome $USER"` is an error. Write `$"welcome {env "USER" ?| "default"}"`.

A definition such as `let now = DateTime.now ()` is evaluated once, when the file runs. Before, it was
evaluated again for every line you typed. For a new value each time, write a function:

<!-- strict -->
<!-- endo-no-check -->
```endo
uses console, clock

let now () = DateTime.now ()

println (now ()).year
```

### Properties

<!-- before -->
<!-- endo-no-check -->
```endo
shell_prompt_separator <- "none"
shell_prompt_color_path <- "#FF6600"
shell_ls_icons <- false
```

<!-- strict: stand-in -->
<!-- endo-no-check -->
```endo
Prompt.separator <- Prompt.Separator.Hidden
Prompt.colorPath <- fun () -> "#FF6600"
Shell.lsIcons <- false
```

- Texts with a fixed set of words became cases of a type. `"two-line"` is now
  `Prompt.Layout.TwoLine`. The type always stands in front. An unknown word was ignored before;
  now it is an error that lists the cases. That also holds for `"arrow"` as the separator and `"enabled"` for the
  transient prompt, which stood in the documentation but had no effect.
- The indicator and all colors except the background are functions. If the value never changes, write
  `fun () ->` in front of the text.
- The shell added a blank to a text for the indicator. It adds nothing to what a function gives, so
  write the blank yourself.
- Properties that are functions can be set, but not read.
- `init.endo`, directory configurations, files that you `source` and the prompt can set and read properties.
  A completer can only read them. In a script or module they are an error.

| Before | After |
|---|---|
| `shell_prompt_preset` | `Prompt.preset` |
| `shell_prompt_indicator` | `Prompt.indicator` |
| `shell_prompt_layout` | `Prompt.layout` |
| `shell_prompt_separator` | `Prompt.separator` |
| `shell_prompt_transient` | `Prompt.transient` |
| `shell_prompt_duration_threshold` | `Prompt.durationThreshold` |
| `shell_prompt_spacing` | `Prompt.spacing` |
| `shell_exit_confirm_timeout` | `Shell.exitConfirmTimeout` |
| `shell_ls_icons` | `Shell.lsIcons` |
| `shell_ls_directory_slash` | `Shell.lsDirectorySlash` |
| `shell_hyperlinks` | `Shell.hyperlinks` |
| `shell_integration` | `Shell.integration` |
| `shell_is_interactive` | `Shell.isInteractive` |
| `shell_prompt_color_background` | `Prompt.colorBackground` |
| `shell_prompt_color_path` | `Prompt.colorPath` |
| `shell_prompt_color_git_clean` | `Prompt.colorGitClean` |
| `shell_prompt_color_git_dirty` | `Prompt.colorGitDirty` |
| `shell_prompt_color_git_staged` | `Prompt.colorGitStaged` |
| `shell_prompt_color_indicator` | `Prompt.colorIndicator` |
| `shell_prompt_color_indicator_error` | `Prompt.colorIndicatorError` |
| `shell_prompt_color_exit_code` | `Prompt.colorExitCode` |
| `shell_prompt_color_duration` | `Prompt.colorDuration` |
| `shell_prompt_color_hostname` | `Prompt.colorHostname` |
| `shell_prompt_color_username` | `Prompt.colorUsername` |
| `shell_prompt_color_separator` | `Prompt.colorSeparator` |
| `shell_prompt_color_badge` | `Prompt.colorBadge` |
| `shell_prompt_color_badge_text` | `Prompt.colorBadgeText` |
| `shell_prompt_color_clock` | `Prompt.colorClock` |

[Shell Configuration](shell/configuration.md) describes each of them.

Lines that set an `agent_…` property give a warning and have no effect. The AI features are not
available for now.

### Commands of the prompt in init.endo

In `init.endo` and in files that you `source`, the rules of files hold: a command needs its `&`, and some commands of
the prompt are functions there. The functions give a `result`, so a `?` stands behind them.

| Before | After |
|---|---|
| `source work.endo` | `& source "work.endo"` |
| `bind ctrl+t transpose` | `(Shell.bind "ctrl+t" "transpose")?` |
| `bind -r ctrl+t` | `(Shell.unbind "ctrl+t")?` |
| `bind --reset` | `(Shell.resetBindings ())?` |
| `source-env "vcvarsall.bat" x64` | `(Shell.loadEnvironment "vcvarsall.bat" ["x64"])?` |
| `set-user-var NAME VALUE` | `& set-user-var NAME VALUE`, or `(Shell.setUserVariable "NAME" "VALUE")?` |
| `jobs`, `fg`, `bg`, `wait`, `history`, `unset`, `dirconfig` | only at the prompt |

`source` without `&` is an error that shows how to write it. `& bind` and `& source-env` are errors that name the
function. At the prompt, you type all these commands without `&`, as before.

Scripts and modules do not have `Shell.bind`, `Shell.unbind`, `Shell.resetBindings` and `Shell.loadEnvironment`, since
these change the session of the user.
They do have `Shell.setUserVariable`.

`source` and `.` can only be used in top-level code, also inside an `if`, `match`, `for` or `try`. In a function they
are an error.

<!-- strict: unchecked -->
<!-- endo-no-check -->
```endo
uses process, env, state, fs.read

if File.exists "work.endo" then
    & source "work.endo"

(Shell.bind "ctrl+t" "transpose")?
```

For definitions that several files share, use `import`, see [Modules](#modules).

### Directory configurations

A directory configuration is written in the new language, so you have to allow each one once again. The file is
always called `.local-env.endo`.

- `dirconfig allow` shows the names that the file defines, first the environment variables and what hides a
  command or an earlier name. Then it asks `y/N`. Without a terminal it needs `--yes`.
- The approval ends if the file changes, as before. Now it also ends if a module changes that the file imports.
  Modules from your own module folders and from the library do not count for that.
- Programs that the file starts are not part of the approval. Endo does not notice if they change.
- `source` cannot be used in a directory configuration. Use `import`.
- With a mistake, nothing of the file runs. If a statement fails while it runs, nothing that it defined stays.
- When you leave the folder, variables and properties get back the value from before, see
  [Directory Configurations](shell/configuration.md#directory-configurations).

## At the prompt

Commands, pipes, redirections, `&&`, `||`, `;`, jobs, here-documents (`<<`), here-strings (`<<<`), `$NAME`, `$(…)`, `$?` and
`export NAME=value` stay. These things are different:

- **The whole line is checked before it runs.** With a mistake anywhere in it, nothing of it runs.
- **Your names win over programs.** After `let test = 5`, the line `test -f x` is an error that shows
  `& test -f x`. An alias such as `let ls ...args = & exa ...args` works as before.
- **A new definition does not change older functions.** They keep the definition they were written with.
- **`$NAME` is one argument**, also with blanks in it, and none if it is empty. `$(…)` as a whole word
  gives one argument for each word of the output. In quotes it is one text.
- **In a command, `"…"` follows the shell:** `"\n"` stays a backslash and an `n`, so `sed "s/,/\n/"` gets
  what you typed. In files and in expressions it is a line break, also at the prompt.
- **`& { A = "1" } x && y` sets `A` for `x` only.** Before, it held for the whole line.
- **`sort`, `head`, `find`, `sum` and the like are always the command** at the start of a line. For the
  function of that name, write `(sort xs)` or `xs |> sort`.
- **Commands inside a function, `if` or loop need `&`**, also at the prompt.
- **`>&2` works** and sends output to the errors.
- **A pattern such as `*.txt` that matches nothing is an error.**
- **A line that could mean two things is an error** that shows both spellings. An example is `2/x`, which could
  be a division or a path.
- **Enter on an unfinished line begins a new line**, for example after `|` or inside a bracket. On an empty last
  line it submits.
- **Ctrl+C at the prompt gives up the line**, as in other shells. Before, it did nothing without a selection.
- **Closing the terminal window ends background jobs too**, as in bash. Before, they went on. A program that you
  start with `nohup` lives on.
- **`exit` and Ctrl+D warn once if a job is stopped**, as in bash. A second time right after that leaves.
- **Times that the prompt shows on a terminal are local times**, as in the table of `ls`. In `println`, in a text and in what
  goes to a file or a program, they are in UTC. See [The Prompt](shell/prompt.md).
- **On Windows, `~` is the folder in `HOME`.** If that is not set, the shell sets it to `USERPROFILE` when it starts.
- **The exit code of a command that you stop with Ctrl+Z is 148** on every system.
- **`source` and `.` cannot be used in a function.** Write them in the line itself; inside an `if`, `match`, `for` or
  `try` they work.

`endo -l` and `endo -i` are accepted, as programs start a login shell or an interactive shell with them.

`… | endo` reads a script, with the rules of a file: commands need `&`. For a line as you would type it, use
`endo -c`.

Endo does not have these forms of other shells, and says what to write:

| Typed | Instead |
|---|---|
| `$((1 + 2))` | `(1 + 2)` |
| `${EDITOR:-vi}` | `(env "EDITOR" ?\| "vi")` |
| `` `cmd` `` | `$(cmd)` |
| `[ -f x ]`, `[[ … ]]` | `test -f x`, or `File.exists "x"` |
| `for x in a b; do …; done` | `for x in ["a"; "b"] do …` |
| `alias ll='ls -l'` | `let ll ...args = & ls -l ...args` |
| `set X Y` | `export X=Y` |
| `umask 077` | `sh -c "umask 077; cmd"` for one command; for the shell itself not available yet |
| `$1`, `$@` | parameters of a function; `args` with `endo -c` |
| `source setup.sh` | `source-env setup.sh` |
| `<(cmd)` | a file; there is no replacement yet |
| `cmd <<EOF` | stays; the line of `<<EOF` can only go on with more of the command line, see [Here-documents](shell/prompt.md#here-strings-and-here-documents) |

## Same text, another result

Most changes give an error, so you cannot miss them. These three do not. Look for them in your files.

**1. `|>` below an `if` or `match`.** A line that starts with `|>` in the column of the `if` or `match` applies
to all of it. Before, it applied to the last branch only.

<!-- strict -->
<!-- endo-no-check -->
```endo
uses console

let addTen x = x + 10

let result =
    if true then
        1
    else
        2
    |> addTen

println result    # 11; before: 1
```

To apply it to the last branch only, write it in that branch: `2 |> addTen`.

**2. The output of a command.** With `let`, you get a `result` and no longer the text alone.

<!-- strict: commands -->
<!-- endo-no-check -->
```endo
uses process

let out = & echo hi
println out       # Ok "hi"; before: hi

let text = (& echo hi)?
println text      # hi
```

**3. Numbers without a result.** `2 ** -1` was 0. An `i64` that got too large went on as a wrong number. Both
stop the program now, with a message that names the place. See [Types](#types) for other ways.

## Scripts and other files

### Commands need `&`

At the prompt you type commands as before. In a file, a command starts with `&`.

<!-- before -->
<!-- endo-no-check -->
```endo
git fetch
git log --oneline | head -n 5
```

<!-- strict: commands -->
<!-- endo-no-check -->
```endo
uses process

& git fetch
& git log --oneline | head -n 5
```

**A command that fails ends the script**, with the exit code of the command. Before, the next line ran.
To go on after a failure, handle it:

<!-- strict: commands -->
<!-- endo-no-check -->
```endo
uses process

try
    & git fetch
with
| Error e -> println $"no fetch: {e.message}"

& git status
```

To use the output, put the command in parentheses. The result is an `Ok` with the text or an `Error`. A
`?` behind it takes the text out and ends the script on an error. `let out = & cmd` without parentheses gives
the `result` too.

<!-- before -->
<!-- endo-no-check -->
```endo
let branch = $(git branch --show-current)
let files = $(git ls-files) |> split "\n"
```

<!-- strict: commands -->
<!-- endo-no-check -->
```endo
uses process

let branch = (& git branch --show-current)?
let files = (& git ls-files | (lines))?

println $"{branch}: {length files} files"
```

`&&`, `||`, `;`, `<<<`, `$?`, `$(…)` and background jobs exist only at the prompt. In a file:

| Before | After |
|---|---|
| `make && make install` | two lines; the second runs only if the first did not fail |
| `git pull \|\| echo failed` | `try` with the command in it and an arm for `Error`, as above |
| `$(cmd)` | `(& cmd)?` |
| `cmd $x` | `& cmd (x)` for a value, `& cmd (env "X" ?\| "")` for a variable of the environment |
| `<(cmd)` | a file, or a pipeline |
| `cmd <<EOF`, `cmd <<< "text"` | `& cmd < file`, or a pipe from another command |

- A pattern such as `*.txt` that matches nothing is an error and ends the script. Before, the command got the
  pattern itself.
- A comment behind a command needs a space: `& make // all`. With `//all` it is an error.
- A function in a pipeline stands in parentheses, as `(lines)` above. Only the last one can give something other
  than a text. Go on with `|>`: `(& cmd | (lines))? |> length`.

### Variables and arguments

<!-- before -->
<!-- endo-no-check -->
```endo
echo "Hello, $1"
echo "Editor: ${EDITOR:-vi}"
let home = "$HOME"
```

<!-- strict -->
<!-- endo-no-check -->
```endo
uses console, env

match args with
| name :: _ -> println $"Hello, {name}"
| [] -> println "Hello"

println $"Editor: {env "EDITOR" ?| "vi"}"
let home = env "HOME" ?| "/"
println home
```

- `args` is the list of the arguments, in place of `$1`, `$2` and `$@`.
- `env "NAME"` gives an option: the variable can be missing. `?|` gives the value for that case.
- `"Hello, $name"` is an error. Write `$"Hello, {name}"`, or `\$` for a dollar sign.
- An unknown escape in `"…"` is an error. Write `"\\d"`, or `'\d'` in single quotes, where nothing is replaced.
- `$((1 + 2))` is `1 + 2`.
- `export NAME=value` is `let export NAME = "value"`. `let global` is gone.

### Types

<!-- before -->
<!-- endo-no-check -->
```endo
let half (x: int): float = x / 2.0
let label (n: int): string = "n=" + string n
```

<!-- strict -->
<!-- endo-no-check -->
```endo
uses console

let half (x: i64): f64 = f64 x / 2.0
let label (n: i64): str = "n=" + toText n

println (half 5)
println (label 5)
```

| Before | After |
|---|---|
| `int`, `float`, `string` | `i64`, `f64`, `str` |
| `string x`, `string_of_int x` | `toText x` |
| `int_of_string s` | `parseI64 s`, which gives a `result` |
| `string_length s` | `grapheme_length s`; also `byte_length`, `codepoint_length` |
| `toList` | `Seq.toList` |
| `Markdown.content md` | `md.content` |
| `1 + 2.5` | `1.0 + 2.5`; with a name `f64 n + 2.5` |
| `"=" * 40` | `repeat 40 "="` |

- Numbers of different types never mix by themselves.
- An `i64` that gets too large, a negative exponent and `xs[i]` outside of the list end the program with a
  message, as a division by zero does. `checkedAdd` and its relatives give an option instead. `bigint` has no
  limit.
- `-2 ** 2` and `-x ** 2` are an error, since they can be read in two ways. Write `(-2) ** 2` or `-(2 ** 2)`.
- `println 4.0` prints `4.0`, not `4`, also in `$"{x}"`. A text inside a record is printed with quotes, as inside
  a list before.
- `[1, 2; 3]` is an error. Write `[1; 2; 3]`, or `[(1, 2); 3]` if the first element is a tuple. `[1, 2]` alone
  stays a list of two numbers.

### Library

| Before | After |
|---|---|
| `ls path \|> …` | `(ls path)? \|> …`, since it gives a `result`; for the current folder `ls "."` |
| `ps \|> …` | `ps () \|> …` |
| `Json.query path text`, which gave a list | gives a `result`: `Json.query path text ?\| []` |
| `File.readLine f`, which gave an option | gives a `result` with an option in it |
| `let use f = File.open p "r"` | `let use f = (File.open p "r")?` |
| `exec "cmd" args` | `(exec "cmd" args)?` |
| `time { … }` | `time fun () -> …`; the same for each `{ … }` as an argument that is a function |
| `s \|> map f` for a sequence | `s \|> Seq.toList \|> map f`; for `take` there is `Seq.take` |
| `length text`, which gave 0 | `grapheme_length text` |
| `rand` | `rand low high` |
| `formatNumber n` | `formatNumber "," n` |
| `sleep 1` | `sleep 1s` |
| `1KB / 1B` | `(1KB).bytes / (1B).bytes` |
| `"n=" + 5` | `"n=" + toText 5`, or `$"n={5}"` |
| `isReadable "file"`, also `isWritable` and `isExecutable` | they take the `mode` of a file that `ls` gives; for a path use `& test -r file` |

`isReadable` with a path gave `true` even for a file that does not exist.

`max`, `min` and `abs` are new. If a script has a function of its own for that, you can delete it.

### Functions

<!-- before -->
<!-- endo-no-check -->
```endo
let greet () = println "hi"
greet

let firstOf xs = (head xs)?
```

<!-- strict -->
<!-- endo-no-check -->
```endo
uses console

let greet () = println "hi"
greet ()

let firstOf (xs: list<i64>) = Some ((head xs)?)
println (firstOf [1; 2])
```

- A function without parameters is called with `()`. The bare name works only at the prompt.
- `?` no longer wraps the result. Before, a function that ended with `(head xs)?` gave `Ok …` by itself, even for
  an option. Now you write `Some (…)` or `Ok (…)`, as in the example.
- `return` is gone. The last expression is the result.
- A name must be defined above its first use. A function that calls itself needs `let rec`.
- `...rest` must be the last parameter.
- `ref` is a reserved word. Give a function, value or parameter of that name another one.
- A function inside another one cannot change a `let mut` around it. Use a `ref`: `let total = ref 0`, then
  `total <- total.value + x`.
- `exit` is allowed only at the top level of a script.
- A function with a command on a line of its own gives a `result`, since the command can fail. Its last line is a
  command or `Ok ()`:

<!-- strict: commands -->
<!-- endo-no-check -->
```endo
uses process

let update () =
    & echo pulled
    & echo made
    println "up to date"
    Ok ()

(update ())?
```

### Values and matches

- A value that nobody uses is an error in a file. Print it, or write `ignore (…)`. For a `result`, `let _ =` is
  not enough. At the prompt, a value is shown as before.
- The condition of an `if` is a `bool`, not a number or text. An `if` without `else` gives no value.
- A `match` must have an arm for every case. The message names what is missing.
- `shape.radius` works on a union only if every case has that field. Otherwise use `match`.
- `==` and `<` compare values of the same type only: `1 == 1.0` is an error. `<` and `sort` do not work on lists,
  tuples and records. Use `sortBy`, as in `sortBy fst xs`.
- A line with `|>` in the column of an `if` or `match` applies to all of it, see
  [above](#same-text-another-result). So do `&&` and `||`, which were an error there before.
- A file from `let use` is closed at the end of its block. Giving it out of the block, for example as the result of
  the function, is an error.
- There are warnings for names that are never used, and for files that nobody closes. The program still runs.
- Indentation uses spaces. A tab is an error.

### Effects

A file whose top-level code does something to the outside begins with a `uses` line.

**The `uses` line is accepted, but not checked yet:** a file without it runs. Write it now all the same,
since it will be checked.

<!-- strict -->
<!-- endo-no-check -->
```endo
uses console, fs.read

if File.exists "/etc/hosts" then
    println "found"
```

| Word | What it stands for |
|---|---|
| `console` | input and output in the terminal, the clipboard |
| `fs.read`, `fs.write` | files and folders |
| `net` | the network |
| `process` | starting programs. It includes all others |
| `env` | variables of the environment, the working directory, user and processes |
| `clock`, `random` | time and random numbers |
| `state` | shared data that changes, properties of the shell, registering a completer |
| `diverge` | code that may never end |

- An exported function in a module needs a `uses` line of its own. Functions in `init.endo` and in scripts do
  not.
- A loop or recursion that visibly comes to an end needs nothing. For any other, write `uses diverge`.
  This is also accepted, but not checked yet; write it now, since it will be checked.
- At the prompt you never write effects.

### Modules

`source` and `run_script` do not exist in scripts and modules. Shared code goes into a module: a file whose name
starts with a capital letter. A module only defines things. It cannot do anything when it is imported.

<!-- before -->
<!-- endo-no-check -->
```endo
# helpers.endo
let shout text = toUpper text

# main.endo
source helpers.endo
println (shout "hello")
```

<!-- strict: module Helpers -->
<!-- endo-no-check -->
```endo
# file: Helpers.endo
let shout (text: str): str = toUpper text
```

<!-- strict -->
<!-- endo-no-check -->
```endo
uses console

import Helpers

println (Helpers.shout "hello")
```

- The types of an exported function must be written out. `let private` hides a definition from other files.
- A module cannot have a `let export`. Scripts and session files such as `init.endo` can.
- A file cannot define a module with the name of one that it imports.

A file sees only its own names, its imports and the library. It no longer sees what `init.endo` or the
prompt defined. An `.endo` file that you run as a command runs in a process of its own. It can no longer
change the directory or the variables of your session. At the prompt, `source file.endo` still does that.

**Interface files.** Until now, Endo compared a module `Tools.endo` with a file `Tools.endoi` beside it, if you
had written one. It no longer reads such files. The types of what a module exports stand in the module itself.
If there is still a `Tools.endoi`, the import gives a warning. You can delete the file. It is planned that
`endo check --signatures` writes such files, for people who review a module; this does not exist yet.

### Completers

<!-- before -->
<!-- endo-no-check -->
```endo
# _stages.endo
let stages _ = ["staging"; "production"]

# deploy.endo
let deploy_complete args prefix = stages ()
Completion.register "deploy" deploy_complete
```

<!-- strict: module Stages -->
<!-- endo-no-check -->
```endo
# file: Stages.endo
let stages (): list<str> = ["staging"; "production"]
```

<!-- strict -->
<!-- endo-no-check -->
```endo
uses state

import Stages

let deploy_complete (args: list<str>) (prefix: str) =
    Stages.stages () |> map Completion.entry

Completion.register "deploy" deploy_complete
```

- A completer gives a list of `Completion`. For plain texts use `Completion.entry`.
- Shared code moves from `_name.endo` to a module `Name.endo` in the same folder.
- The `uses` line also names what the completer does later, for example `fs.read`.

### JSON

In files, `open_json` and `open_csv` are gone, and so is `open-json "f" as { … }`. For JSON there is `Json.query`;
it takes a path and a text. Typed readers for JSON and CSV are planned. At the prompt,
`open-json "f" as { … }` stays.

<!-- strict -->
<!-- endo-no-check -->
```endo
uses console

match Json.query ".name" "{\"name\": \"endo\"}" with
| Ok values -> println values
| Error message -> println message
```

### Formatting

`endo format` writes files in the new language, see [Formatting](format.md). Comments stay. If a file cannot be
written, it stays as it was.

## What is missing for a while

- **Tables from commands** such as `docker ps` and `git log`, and your own definitions for them. You see the
  plain output of the command. `jobs |> …` goes with them: `jobs` lists the jobs as text and has no records.
- **The debugger**, `endo --dap`.
- **Compiling to WebAssembly**, `endo -o` and `--wasm-no-tail-call`.
- **In editors:** at first there are error messages, hover, completion and go to definition. Other functions
  follow.
- **AI features.** The `agent_…` properties have no effect, and the MCP functions give an error.
- **`requires`, `ensures` and other conditions.** `endo check` reads them, but looks only at the names in them. A
  program with one is refused when you run it.
- **`<(…)` and `>(…)`.**

`endo --check` and `--unused-detection` are replaced by `endo check FILE`.

If you depend on one of these, [stay with the old language](#staying-with-the-old-language) for now.
