# The Prompt's Front End Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A line typed at the prompt, `init.endo`, a directory config, a completer and `endo -c` become typed trees of version 4 that the Isoline engine runs.

**Architecture:** The strict parser gets a second dialect. It rewrites prompt syntax to nodes that the checker knows already, so the resolver, the inference and the lowering change little. A `PromptScope` keeps the names of earlier commands in layers. `PromptFrontEnd` owns both, hands out one tree after the other and learns after each run which definitions count.

**Tech Stack:** C++23, `src/frontend`, `src/typedtree` (version 4), Catch2.

**Spec:** `docs/superpowers/specs/2026-12-22-strict-verified-language-design.md` ("Files and the prompt", "When a program stops", "The switch") and `docs/superpowers/specs/2026-12-23-commands-in-the-typed-tree.md`. The tree: `docs/internals/typed-tree.md`, version 4, "Prompt commands". The other side: the plan `2026-12-23-prompt-on-isoline.md` of the runtime session.

## Global Constraints

- The base is the integration of part C (`integrate/part-c`, C1), which has `Checker`. Tasks 1, 2, 15a and 17a need nothing of it and start from `feature/strict-front-end`. From Task 5 on, version 4 of `src/typedtree` (f0670e59 or later) and the lowering of commands (C2) are needed too.
- Do not change `src/typedtree/`; ask the runtime session.
- `endo-frontend` must not link or include CoreVM or Isoline. It runs nothing, reads no environment variables, and reads modules only through the `core::platform::FileSystem` that it is given.
- Files stay strict. Nothing in this plan may change what the parser or checker accepts in a file; `tests-strict/` passes unchanged after each task.
- Never a silent difference from what a shell does: a line means what it means in a shell, or it is an error that names what to write.
- If two readings of a line are possible and neither is the habit, the error shows how to write both.
- The name `session:17` never appears in a message.
- `AGENT.md` applies: tables instead of branches, injected dependencies, `std::expected`, no C-style loops, no `NOLINT`, Doxygen on public declarations, `clang-format`, warnings are errors.
- A file has at most about 600 lines. `Parser.hpp` only gets declarations.
- Test only what a task adds, by filter; the whole of `test-endo-frontend` once at the end of a task.
- Commits end with `Signed-off-by: Christian Parpart <christian@parpart.family>`.

"Run `[tag]`" below means:

```bash
cmake --build --preset clang-debug --target test-endo-frontend
./build/clang-debug/src/frontend/test-endo-frontend "[tag]"
```

New tests carry the tag that the task names. Every new `.cpp` goes into `src/frontend/CMakeLists.txt`.

## Review Focus

1. **A name hides a program in daily use:** after `let test = 5`, the line `test -f x` must not compute anything. It is an error that shows `& test -f x`. Task 2.
2. **Words with odd characters:** `git show HEAD~1:a.cpp`, `git stash drop stash@{0}`, `chmod +x f`, `dd if=a of=b`, `kill %1`, `grep -v '^#' f` reach the program exactly as written. Task 3b.
3. **A definition in a part that did not run:** `let x = 1`, then `false && let x = 2; x` must not show 1 and must not crash. It is an error that says why. Task 6.
4. **A built-in command of another shell,** such as `umask 077` or `alias a=b`: macOS has programs of these names that do nothing and end with 0. The line is an error that says what to do. Task 12.
5. **A pasted block** with CRLF line ends, tabs, a here-document and a `\` at the end of a line means the same as with plain line ends. Task 8.

---

## Decisions

### D1. A line is a list of parts

- A line is divided into *parts* by `;`, a line break, `&&`, `||` and `&`. Each part becomes one tree. Only the top level of a line is divided.
- `&&` and `||` have the same rank and go from left to right, as in shells. A part that is skipped leaves the state for the next `&&` or `||` as it was.
- A line break divides like `;`: the next part runs also after a failure, as in a shell. A line that begins with `|`, `|>`, `&&` or `||` continues the part above it. A line that begins further right continues only a construct of row 4 or 5 in D2, such as `let f x =` or `if x then`, and so do `else`, `elif` and `with`. An indented line below a command or a value is a part of its own: `echo one` and an indented `echo two` are two commands, as in a shell.
- `cmd & cmd2` starts the first in the background and goes on **(call: as in every shell)**. `a && b &` is an error (agreed).
- **`&&` between truth values.** If the text behind `&&` or `||` starts a command by D2, or the part in front is a command, it divides the line. `ls` and `ps` of row 12a in D2 count as commands there. Otherwise it is the operator on truth values. So `x > 3 && echo big` works, and `a && b` with two truth values is one value. A function of the user that is called without `()`, or one with `...rest`, counts as a command there, so `x > 3 && check` calls `check`. But it does not divide the value of a `let` or of `<-`: `let ok = x > 3 && check` is one value, and so a type error that shows `check ()`, since `ok` would be only `x > 3` otherwise. **(call: both habits work, and the text decides, not the types)**
- What a part in front of `&&` or `||` must be: a command, a statement, or an expression of type `unit`, `bool` or `result`. A `bool` decides and is not shown; `false` counts as failed with code 1. Any other type is an error: `a value of type X cannot decide whether the next command runs`. For `x > 3 && println "big"`, where the operator gets a `unit`, the hint is `if x > 3 then println "big"`. **(call: a value whose truth would have to be guessed is a trap)**
- With `endo -c` everything is the same: `endo -c '42'` shows 42, as today. `args` has the arguments behind the text. The exit code is that of the last part that ran, or of `exit`.
- The words `true` and `false` alone as a part are the commands of every shell: they show nothing and end with 0 and 1. **(call)**
- The whole line is checked before its first part runs. A mistake anywhere means that nothing runs. **(call: half a line that ran is worse than none)** Behind a part that can change the names (`cd`, `source`, `.`, `dirconfig`), this first check looks at syntax only.
- Right before a part runs, it is read again if the names have changed since. So `cd project && build` finds a `build` from the config of `project`.
- Ctrl-C, `exit` and an abandoned program end the line. A failed check counts as a failure with code 1.

### D2. What a part starts with

The first row that fits counts. "Name" is the longest start of the first word that is a name, with dots.

| # | The part starts with | It is |
|---|---|---|
| 1 | nothing, or a comment with `#` | nothing |
| 2 | something from the first table in D5 | an error with the replacement |
| 3 | `&` | a command, as in files |
| 4 | `let`, `if`, `match`, `for`, `while`, `try`, `fun`, `lazy`, `assert`, `assume`, `break`, `continue`, `yield`, `unreachable`, `private` | that construct |
| 5 | `type X` followed by `=`, `<` or `'`; `seq {`; `module X =`; `import X` with only capitalized parts; `open X` if a module `X` is in scope | that construct. Otherwise it is a program: `seq 1 5`, `open Documents`, `module load gcc` **(call: `open` is a program on macOS)** |
| 6 | `export`, `exit`, or `NAME=` directly followed by the value | see D4 |
| 7 | `true` or `false` alone | see D1 |
| 8 | a whole number literal, also with a unit; `(`, `[`, `{`, `-` and a digit | a value. So is a word such as `1+2` or `3*x`: numbers and values in scope, with operators between them, if it stands alone or an expression goes on behind it. With anything else behind it, as in `gcc-13 a.c` with a value `gcc`, it is an error that shows `& gcc-13 a.c` and `gcc - 13`. With a `/` in the word, only numbers make a value. `7z x a.zip`, `2to3 f` and `192.168.0.1` are commands |
| 9 | a string | an error if it stands alone and has a `/` or is only one variable, as `"/opt/my app/run"` or `"$SHELL"`: it shows `& "…"` for the program and `println "…"` for the text. The same if `*`, `..` or `-` alone or `> out.txt` follows. Otherwise a value if it stands alone or if `.`, `?`, `;`, `&&`, `\|\|`, `\|>` or an operator with blanks on both sides follows. Otherwise the path of a program: `"/opt/my app/run" --all`. So is a string with a `/`, or of one variable, in front of a redirect: `"/opt/my app/run" > a.log`. A word with `$` is a value only if `\|>`, `==`, `!=` or `?\|` follows: `$HOME \|> println`; `$EDITOR a.txt` is a command |
| 10 | a word with `/`, or one that starts with `~` or `.` | a program. If it is `a/b` with values of the user, or one and a number, as `x/2` and `2/x`: an error that shows `a / b` and `./a/b` **(call)** |
| 11 | a name of the user that is in scope | see below |
| 12 | `ls` or `ps`, if a `\|>` follows in the part before any `\|` | the list of the function: `ls \|> …` is `(ls ".")? \|> …`, `ls src \|> …` is `(ls "src")? \|> …`, `ps \|> …` is `ps () \|> …`. An option such as `-a` is an error there, and so are several operands, a pattern and a redirect, as in `ls a b \|> f`: it shows `(& ls a b)? \|> …` **(call: as today)** |
| 12a | `ls` alone or with one folder, or `ps` alone, without a redirect, `\|` or `&` behind it | the value of the function: `ls` is `ls "."`, `ls src` is `ls "src"`, `ps` is `ps ()`. It is shown as a table, with hidden files, and an `Error` is a failed part. In front of `&&` and `\|\|` it counts as a command: it is shown, and its failure decides. An operand that is quoted or a value is a name and not a pattern: `ls "photos [2024]"` is `ls (Command.quote "photos [2024]")`. The same in row 12 |
| 12b | `ls` with a word that begins with `-`, or `ps` with any argument | the program of the system, also in front of `\|`: `ls -la`, `ps aux`. Where there is none, as on Windows, a message says so, and that `ls` without options is built in |
| 12c | any other `ls` or `ps`: with `\|`, a redirect, `&`, several operands, a pattern, also behind quotes as in `"my dir"/*.txt`, `...list`, or `$NAME` or `$(…)` as a whole word, which can be none or several | the built-in command, one name for each line |
| 13 | `env` or `exec` followed by a string | the function, as in `env "HOME"`; but `env "A=1" make` is the program, and with a `/` or only one variable in the string, as `env "/bin/zsh"`, it is an error that shows both. `exec` is the function only if a list follows the string; otherwise it is the error of row 16 that names `cmd; exit` **(call: today's documents use it everywhere)** |
| 14 | a built-in command, or one of `env fold join last split sum time zip` | the command. The library functions of these names are written in parentheses or behind `\|>`: `(sort xs)`, `xs \|> sort` **(call: `sort file`, `time make` and `zip -r a.zip d` are habits; which programs are installed must not matter)**. If there is a function of this name, and any argument is a list such as `[1; 2]`, the name of a list of the user, or a function or such a list in parentheses, an error shows both, as `(sort xs)` and `& sort xs`: `join "," xs`, `head 3 xs`, `find (_ > 1) xs`. `sort [ab].txt` has a pattern |
| 15 | another name of the library that is not in the second table of D5, or a capitalized name in front of a dot whose module or type is in scope | a value or call: `println "a"`, `Json.query …`. If `>` or `>>` and what looks like a file follow, as in `println "a" > log.txt`, it is an error that shows `File.writeAll "log.txt" (…)` and `& println "a" > log.txt`. The same for a function of the user. A name without `.` or `/`, as in `> log`, stays an unknown name |
| 16 | a name from the second table in D5 | an error with the replacement |
| 17 | anything else | a command |

**Names of the user (row 11)** are those from earlier commands, `init.endo` and directory configs.

| The name is | What follows | It is |
|---|---|---|
| any | `<-` | an assignment. With an unknown name it is an error too, never a command |
| a function `unit -> T` | nothing, or `\|>` | a call with `()` |
| a function with `...rest` | words | a call; the words are read as those of a command, see D3 |
| another function | anything | a call, as in files |
| a value | nothing, `.`, `[` without a blank, `?`, `,`, `\|>`, or an operator with blanks on both sides or on none | an expression. Not if `*`, `..` or `-` is the last word, or a word that is not in scope follows `>` or `<`, as in `code ..` and `x > out.txt`: then as in the next row. The same for a field with a path or an unknown name behind it, as in `x.sh a.txt` |
| a value | anything else, such as `-f x` or a word | an error that shows `& name …` for the program |
| a value or function | `\|` | an error; for the text of a value it shows `cmd <<< (name)` |
| not a function, and the word goes on with an operator and a number or another name in scope (`x-1`, `x*y`) | | an expression. With anything else the whole word is a program: `test-runner` with a value `test`. If the name is a function (`git-lfs` with a function `git`), the whole word is a program |

- A name of the user wins over a command and over the library, since aliases depend on it: `let ls ...args = & exa ...args`.
- `x = 3` is an error that names `let x = 3` and `x <- 3`. `x=3` alone names `let x = 3` and `export x=3`. **(call: in a shell it sets a variable of the shell, which Endo has not)**
- A bare word is read like this only at the start of a part. In the body of a function, a branch or a loop, a command needs its `&`, also at the prompt. The message says so. **(call: names of parameters would make the meaning of a word hard to see)**
- In parentheses the rules of files hold.
- `let x = git status` is an error that shows `let x = (& git status)?`. The same for `let a = ls | wc -l`.
- `let files = ls` is an error that shows `(ls ".")?`, and `let files = ls "src"` one that shows `(ls "src")?` for the list and `(ls "src")` for the result.
- A `let` whose value or body ends with `ls` or `ps` alone is an error too, also over several lines and as `let f () = ls`: it would be the function itself. Whoever means that writes `fun folder -> ls folder`. For a function of the user, as in `let a = build`, the name is a value as in files.
- `//b` right behind an expression is an error, also at the end of a statement in a body: in a shell it would be an argument, and as a comment it would disappear. `// b` is a comment.

### D3. Words of commands at the prompt

These rules hold in every command of a typed line, also behind `&`.

| Written | Meaning |
|---|---|
| `$NAME`, `${NAME}` | the variable of the environment; empty text if it is not set, as in shells and today |
| `$?` | the exit code of the last part that ran, as text. In an expression it is an `i64` |
| `$(command)` | its output. In it stands a pipeline without `&`; `&&`, `\|\|` and `;` in it are errors |
| the same as a part of a word or in `"…"` | the text at this place, never divided |
| `$NAME` as a whole word | one argument, or none if it is empty. It is not divided at blanks **(call: as in zsh, fish and today; a program that gets `-a -b` as one argument complains)** |
| `$(command)` as a whole word | one argument for each word of the output, as in bash and zsh |
| `>&2`, `1>&2` | the output goes to where the errors go: `outputToErrors` |
| `\` in front of a character that is no letter and no digit | that character without its meaning: `My\ Files`, `\;`, `\*` |
| `\` in front of a letter or digit | an error, as in files, except in a path from a drive such as `C:\Users` |
| `\` at the end of a line | the command goes on in the next line |
| `"…"` | as in a shell: `\` counts only in front of `$`, `` ` ``, `"`, `\` and a line end. Everywhere else it stays, so `"\n"` and `"\."` are two characters each |
| `#` in front of a word | a comment. `//` and `(*` start none in a command: `echo a //b` has two arguments |
| `'…'` | literal |
| `$"…{x}…"`, `(expr)`, `...list`, `*`, `?`, `[a-z]`, `{a,b}`, `~` | as in files. A pattern that matches nothing is an error |

- In expressions of a typed line, `$NAME`, `${NAME}`, `$?` and `$(…)` are values of type `str` (`$?`: `i64`), also in `"…"`. Apart from that, strings in expressions are those of files, with their escapes.
- `$name`, if `name` is a value of the user that was not made with `let export`, is an error that shows `(name)` and `(env "name")`. **(call: which of them was meant is not certain)**
- **Function with `...rest`:** its arguments are words as above. Each gives one element, a pattern one for each file. Redirects, `&` and `|` behind it are errors that name the program in it. **(call: such a function is no stage; an alias in a pipeline does not work today either)**
- **`cmd |> f`** is `(& cmd)? |> f`.
- **Here-documents.** `<<EOF` takes the lines up to one that is only `EOF`; `$NAME`, `${NAME}`, `$?`, `$(…)` work in it, and `\` in front of `$`, `` ` `` and `\`. With `<<'EOF'` or `<<"EOF"` nothing does. `<<-EOF` removes tabs at the start of lines. `<<< word` gives the word and a line break; `<<< (expr)` works too. All of them are for the first stage only, and only one per command. **(call: the tree has one `input`)**

### D4. Commands that the front end rewrites

| Written | Becomes |
|---|---|
| `A=1 B=2 cmd` | the variables of the command. In front of a built-in command it is an error, as in files; the hint quotes the name: `LC_ALL=C "sort" f` |
| `export X=y Z=w` | `Env.set` for each. The value is one word: not divided, no patterns, `~` at its start and behind `:` |
| `export X`, `export` | errors that name `export X=value` and `env` |
| `exit`, `exit 3`, `exit $?` | the built-in `exit`; without a number with `$?` **(call: as in shells)** |
| `agent_x <- …` | a warning: the AI features are not available yet, and the line has no effect. It is no mistake of the file |
| `unset`, `jobs`, `fg`, `bg`, `wait`, `bind`, `history`, `dirconfig`, `source`, `.`, `source-env`, `set-user-var` | `builtinCommand`. All but `jobs` and `history` are the only stage of their command |
| `source f`, `. f` | the shell runs the file after this part. If the name is written out and does not end with `.endo`, it is an error that names `source-env` for files of other shells |
| `cmd &` | `command` with `background`; an error with a function stage |

**`& { A = "1" } x && y`** sets `A` for `x` only. Today it holds for the whole line. **(call: `A=1 x && y` in a shell)**

### D5. What is dropped

Two tables. The first, `DroppedSyntax`, is about how something is written: how it starts, message, replacement.

| Written | Replacement in the message |
|---|---|
| `$((1 + 2))` | `(1 + 2)` |
| `${x:-y}` and relatives | `(env "x" ?\| "y")`; the others: an expression with `env "x"` |
| `$1` … `$9`, `$@`, `$*`, `$#` | parameters of a function, or `args` with `endo -c` |
| `set -e`, `set X Y` | `export X=Y`; options of other shells do not exist |
| `$$`, `$!` | `jobs` shows the jobs |
| backticks | `$(command)` |
| `$'…'` | `"…"` with the same text |
| `[ … ]` with an option or `=` in it, `[[ … ]]` | `test …`, which is a program, or an expression such as `File.exists "x"` |
| `! cmd` | `cmd \|\| …` |
| `if …; then`, `for x in a b; do`, `while …; do`, `case`, `function f`, `f() {`, `{ cmd; }`, `(cmd; cmd)` | the construct of Endo |
| `<(…)`, `>(…)` | a file; "not available yet" |
| `2>&-`, `>&3` and the like | `2>/dev/null`; other channels do not exist |
| `X+=y` | `export X=$X…`, as in `export PATH=$PATH:/opt/bin`; in front of a letter or digit `${X}` |
| `xs=(a b c)` | `let xs = ["a"; "b"; "c"]` |
| `cmd \|& cmd2` | `cmd 2>&1 \| cmd2` |
| `> file` without a command | `true > file` |
| `\ls` | `& ls`; a function of the user with this name does not count behind `&` |
| `!!`, `!$` | Ctrl-R |
| `open-json f as …`, `… as Type` | `Json.query` |

The second, `ForeignCommands`, has the names of built-in commands of bash and zsh that a program of the same name cannot replace, because they change the shell itself. macOS has programs such as `/usr/bin/umask` that do nothing and end with 0. The names count in every stage of a typed line, also behind `&`. A name of the user comes first, and `"umask"` in quotes means the program.

| Names | Replacement in the message |
|---|---|
| `alias`, `unalias`, `autoload`, `functions`, `unfunction` | `let ll ...args = & ls -l ...args` |
| `declare`, `typeset`, `local`, `readonly`, `integer`, `float` | `let x = …` |
| `mapfile`, `readarray` | `let xs = (& cmd \| (lines))?` |
| `eval` | the command itself; `source-env` for a script that prints variables |
| `exec` with a word | `cmd; exit` |
| `command`, `builtin`, `noglob`, `nocorrect` | `& cmd`; for `command -v x`: `which x` |
| `type`, `whence`, `hash`, `rehash`, `unhash` | `which x`; new programs are found without help |
| `pushd`, `popd`, `dirs`, `pushln` | `cd`; there is no stack of directories |
| `umask`, `ulimit`, `limit`, `unlimit` | `sh -c "umask 077; cmd"` for one command; "not available yet" for the shell |
| `trap`, `times` | `try … finally`, `time cmd` |
| `shift`, `getopts`, `zparseopts` | parameters of a function, or `args` |
| `set`, `shopt`, `setopt`, `unsetopt`, `emulate`, `enable`, `disable`, `zmodload`, `zstyle`, `sched`, `ttyctl` | options of other shells do not exist |
| `bindkey`, `zle`, `vared` | `bind` |
| `complete`, `compgen`, `compopt`, `compctl`, `compadd`, `compdef` | `Completion.register` in a completer |
| `fc` | Ctrl-R, `history` |
| `disown`, `suspend`, `coproc` | `jobs`, `bg`; the rest is not available |
| `logout`, `bye` | `exit` |
| `chdir` | `cd` |
| `return`, `caller` | the last expression of a function is its result |
| `until`, `select`, `foreach` | `while not …`, `for x in xs do` |
| `help` | `cmd --help` |
| `:` | `true` |

`let x=1` of bash is a `let` of Endo and means the same. These stay ordinary programs or commands of Endo: `printf`, `test`, `time`, `kill`, `echo`, `pwd`, `read`, `bind`, `history`, `log`, `r`. **(call: `log` and `r` are built-in only in zsh, and `log` is a program of macOS)**

Messages in files that promise something of the first table "at the prompt" lose the promise.

### D6. Names across lines

- Each definition belongs to a *layer*: the prompt with `init.endo` and sourced files, or one directory config.
- A name means its newest definition whose layer is there and which counts. A type and a value can have the same name; among values, cases and types that can be called, and between a module and an older value, the newest counts. If a layer goes, what it hid is visible again. A definition typed while a config is active belongs to the prompt and stays.
- `import` and `open` count like definitions, at the time when they ran. A module is read once for the life of the shell, counted from the first part that is given out with it. So one with a mistake is read again at the next import. If its file is different later, a notice says once that the shell keeps the version it has read.
- A typed `import Text` looks in the user's module folders first, then in the working directory. A module from the working directory is announced with its path the first time. In a session file, the folder of the file comes first, as in every file.
- A new definition does not change older functions. A type that is defined again is a new type. If a message has both, the older one is called `Point (defined earlier)`.
- `private` at the typed prompt is an error. In `init.endo`, a config and a sourced file it keeps the name from the prompt.
- Everything named at the top level outlives its part, also what is private, since kept functions may use it. Private bindings are not exported.
- `let use` at the top level outlives its part. It is closed when the shell ends, or when its layer goes. Defining the name again does not close it. **(call: a function may still use it)**
- A mutable value can be assigned to from later lines, and every function sees the new value.
- **What is released.** A definition is given to the engine for release, once, if all of this holds: it counted; no name in any layer means it any more, also after closing layers; no function, lambda, `lazy`, `seq` or closing function of another session tree uses it, and no `main` uses it as a function value or in a partial application; none of these in its own tree does either (a function that calls itself and its own `initTopLevel` do not count); it is no `let use`. Types are never released. After that no tree imports the name. A value that a later line only showed can go, since that `main` has run.
- Session files see neither the prompt nor each other, as the spec says. What a completer defines never reaches the prompt.

### D7. What counts after a run

- The engine gives the numbers of the bindings that count. Types count always, `import` and `open` if the tree ran.
- After a failure, the prompt, `init.endo` and sourced files keep what counts. A directory config keeps nothing.
- If a later part uses a binding that a part before it should have defined but did not, the later part fails: `'x' has no value, since the command that defines it did not run`. It never falls back to an older `x`.
- **Mistakes in session files.** In `init.endo`, every statement that checks is run. A faulty one is left out, and so is each one that uses a name from it, with a message for each. An older definition of such a name does not step in. A typed line, a directory config, a sourced file or a completer with a mistake does not run at all **(call: whoever typed `source` is there to correct it)**.

### D8. Strict and lenient

| Rule | At the prompt |
|---|---|
| unused value or result | lenient for the part itself: it is shown or decides. Strict in blocks |
| effects, `uses`, measures of recursion (plan 1.2) | inferred, never asked for |
| types of functions | inferred |
| exhaustive matches, types, number sizes | strict, as in files |
| capture of a `let mut` local, places of `yield`, `break`, commands | strict |
| a type that is not known at the end of the part, as in `let mut xs = []` | an error that asks for a type. In a file, a later line could tell it |
| clauses of plan 1.3 | `not supported yet`, as in files |

**What a bare value does,** by its type:

| Type | Effect |
|---|---|
| `unit` | nothing is shown |
| `result<T, E>` | `Error` ends the part as a failure, with its code and message. `Ok ()` shows nothing, another `Ok` is shown |
| a command as the part | as `(& cmd)?`: it prints, and the value of a function stage is shown |
| a function | an error that shows its type: `'f' needs an argument: i64 -> str` **(call: `<function>` helps nobody)** |
| any other | `Prompt.show` |

### D9. When a line is incomplete

- `Incomplete`: the first error is that the text ends where more is needed. That is an open bracket, string, comment or here-document, or an end behind `|`, `|>`, `&&`, `||`, `\`, `=`, `->`, `then`, `else`, `do`, `with` or another operator.
- Then Enter adds a line and no error is shown. On an empty last line, Enter submits, so that nobody is stuck; the error is shown then. **(call)**
- The history, which belongs to the shell, does not keep a line that begins with a blank.
- A complete text runs at once, also a function on several lines. Shift+Enter adds a line, as today.

---

## Files

| Path | Responsibility |
|---|---|
| `src/frontend/syntax/PromptStart.{hpp,cpp}`, `PromptText.{hpp,cpp}` | D2: what a part starts with |
| `src/frontend/syntax/DroppedSyntax.{hpp,cpp}`, `src/frontend/catalogue/ForeignCommands.hpp` | D5: the two tables |
| `src/frontend/syntax/PromptLine.{hpp,cpp}` | Parts of a line, and whether it is complete |
| `src/frontend/syntax/ParserPrompt.cpp` | The parser's functions for the prompt |
| `src/frontend/syntax/PromptWords.{hpp,cpp}` | D3: variables, substitutions and `\` in words |
| `src/frontend/syntax/HereDocument.{hpp,cpp}` | Here-documents and here-strings |
| `src/frontend/catalogue/ShellProperties.hpp` | The one table of properties |
| `src/frontend/prompt/PromptScope.{hpp,cpp}` | D6: names, layers, hiding |
| `src/frontend/prompt/PromptCheck.{hpp,cpp}` | One part or session file through checker and lowering |
| `src/frontend/prompt/PromptTypes.hpp`, `Prompt.{hpp,cpp}` | `PromptFrontEnd` and `PromptInput`, the interface to the shell |
| `src/frontend/syntax/WordScope.hpp` | What the parser asks about a name |
| `src/frontend/prompt/PromptView.{hpp,cpp}` | Highlighting and diagnostics |
| `src/frontend/prompt/SessionModules.{hpp,cpp}` | Modules for the life of the shell |
| `src/frontend/check/LowererPrompt.cpp` | D8 and D4 in the tree |
| `src/frontend/check/LowererProperty.cpp` | Shell properties in the tree |
| `src/frontend/testdata/prompt-lines.txt` | Lines that people type, and what they are |

## Interface between the front end and the shell

The runtime session implements against this. It changes only by agreement.

```cpp
// src/frontend/prompt/PromptTypes.hpp: what the other headers share
namespace endo::frontend
{

/// Where definitions belong. The front end gives out all values but Prompt and Limit.
enum class Layer : uint32_t
{
    Prompt = 0,         ///< What is typed, `init.endo` and sourced files.
    Limit = UINT32_MAX, ///< No layer has it; it says how many there can be.
};

/// The files that run in the prompt's session.
enum class SessionFile : uint8_t { Init, DirectoryConfig, Completer, Sourced };

/// How the part before ended. The shell maps the engine's outcome: Completed is Succeeded; Failed and
/// CheckFailed are Failed; Cancelled, Exited and Abandoned are Stopped, after which nothing follows.
enum class PartEnd : uint8_t { Succeeded, Failed, Stopped };

/// What can be done with an input.
enum class InputStatus : uint8_t
{
    Empty,      ///< There is nothing to run.
    Incomplete, ///< More text is needed.
    Faulty,     ///< It has mistakes, and nothing of it runs.
    Ready,      ///< It can run. An init.endo or a config can have mistakes all the same, see leftOut().
};

/// One tree to run.
struct PromptPart
{
    std::string session;                  ///< The name of the tree, such as "session:17".
    Layer layer {};                       ///< What its resources and variables belong to.
    SourceRange range;                    ///< Its place in the input.
    typedtree::Tree tree;                 ///< The tree, of kind session.
    /// Modules that it needs, dependencies first. One can come again; the engine ignores a name that it has.
    std::vector<typedtree::Tree> modules;
    std::vector<Diagnostic> notices;      ///< To show before it runs, such as where a module was found.
};

// SourcePosition, a place between two characters such as that of the cursor, comes from
// <frontend/SourcePosition.hpp>.

/// A definition that nothing can reach any more. The engine drops its value.
struct ReleasedDefinition
{
    std::string session; ///< The tree that defines it.
    std::string name;    ///< Its name as that tree exports it, such as "x:2".
    auto operator<=>(ReleasedDefinition const&) const = default;
};

/// What a name of a session file is.
enum class DefinedKind : uint8_t { Function, Value, Property, Type, Module, EnvironmentVariable };

/// A name that a session file brings to the prompt.
struct DefinedName
{
    std::string name;
    DefinedKind kind {};
    std::string type; ///< As text; empty for the last three kinds.
    auto operator<=>(DefinedName const&) const = default;
};

/// A file that belongs to a session file, with its text.
struct NeededFile
{
    std::filesystem::path path; ///< As ModuleSource::canonical() gives it.
    std::string text;
};

/// Why a statement is left out.
enum class LeftOutReason : uint8_t
{
    Faulty,      ///< It has a mistake.
    NeedsFaulty, ///< It uses a name that a faulty one defines.
};

/// A statement of init.endo or a config that does not run. diagnostics() has the message.
struct LeftOutStatement
{
    SourceRange range;
    LeftOutReason reason {};
};

/// The text of an earlier input.
struct PromptSource
{
    std::string file; ///< Empty for a typed line.
    std::string text; ///< Its whole text.
};
}
```

```cpp
// src/frontend/prompt/Prompt.hpp
namespace endo::frontend
{

/// A line or file that is being run. Belongs to its PromptFrontEnd, which must outlive it. Can be moved.
class PromptInput
{
  public:
    [[nodiscard]] InputStatus status() const noexcept;

    /// What is wrong or suspicious, in the order of the places. With Incomplete: why it is not complete.
    [[nodiscard]] std::span<Diagnostic const> diagnostics() const noexcept;

    /// The statements that do not run although the status is Ready; none for a typed line.
    [[nodiscard]] std::span<LeftOutStatement const> leftOut() const noexcept;

    /// What a session file runs: first the file itself, with exactly the text that runs, then every module
    /// that it needs, directly or not, sorted by path. Left out are only the modules that were found in the
    /// shell's own module folders (`moduleFolders` of the constructor) or in the library. What counts is the
    /// folder in which a name was found, not where a link there leads: a module behind a link in the folder
    /// of the config is in the list, one behind a link in a module folder is not. None for a typed line. The
    /// trust in a config covers exactly these texts: they are what next() gives out, even if a file changes
    /// in between.
    [[nodiscard]] std::span<NeededFile const> neededFiles() const noexcept;

    /// Finds the next part that has to run, and leaves out those that `&&` and `||` skip.
    /// @param previous How the last part ended; Succeeded for the first call.
    /// @param folder The working directory now. Imports of a typed line are looked for there; a file ignores
    ///               it.
    /// @return The part; nothing at the end; or errors that appeared only now. After errors the caller shows
    ///         them, sets `$?` to 1 and calls next(PartEnd::Failed, …).
    [[nodiscard]] std::expected<std::optional<PromptPart>, std::vector<Diagnostic>> next(
        PartEnd previous, std::filesystem::path const& folder);
};

/// Makes trees of what is typed, and knows which names are in scope. Belongs to one thread.
class PromptFrontEnd
{
  public:
    /// @param catalogue The built-in functions and types; must outlive this object.
    /// @param files Where modules are read from; must outlive this object.
    /// @param moduleFolders The user's folders for modules and those that come with Endo, in this order.
    PromptFrontEnd(Catalogue const& catalogue,
                   core::platform::FileSystem const& files,
                   std::vector<std::filesystem::path> moduleFolders);

    /// Reads and checks a typed line, or the text of `endo -c`. Runs nothing and defines nothing.
    /// @param source The text without its last line break; several lines have breaks only between them.
    /// @param folder The working directory.
    [[nodiscard]] PromptInput readLine(std::string source, std::filesystem::path const& folder);

    /// The same for a session file, which is one part. The shell compares the hash of neededFiles() with the
    /// trusted one before it calls next(). If they differ, it drops the result, which then had no effect.
    /// @param layer Layer::Prompt for Init, Sourced and Completer; for a config one from openLayer().
    [[nodiscard]] PromptInput readFile(std::string source, std::filesystem::path const& path,
                                       SessionFile kind, Layer layer);

    /// The files whose content belongs to the hash of a directory config. Runs and remembers nothing.
    /// @param path The config.
    /// @return The same list as PromptInput::neededFiles(), so the config itself comes first; or why the
    ///         config cannot be read. A module that is missing is left out. One that this shell keeps has the
    ///         text that it keeps, not that of the disk, so a new shell asks again if it differs.
    [[nodiscard]] std::expected<std::vector<NeededFile>, std::string> configFiles(
        std::filesystem::path const& path) const;

    /// The names that a directory config brings to the prompt. Runs and remembers nothing.
    /// @param files What configFiles() gave for the config. The config and these modules are not read
    ///              again, so the names belong to exactly these texts. A module that belongs in the list but
    ///              is not in it counts as missing.
    /// @return The names in the order of the config's text, without private ones and those of statements that
    ///         would be left out; or why there are none, as for an empty list.
    [[nodiscard]] std::expected<std::vector<DefinedName>, std::string> definedNames(
        std::span<NeededFile const> files) const;

    /// Has to be called after each part that next() gave out, before the next call of a function that changes
    /// something. The const functions sourceOf(), scope(), look(), examine(), configFiles() and
    /// definedNames() can be called in between; sourceOf() then knows the tree that just ran, also if it
    /// defined nothing.
    /// @param counted The numbers of the exported bindings that count. An empty list: the tree ran, but nothing
    ///                counts, as with a config that failed half way; its modules stay and are not given out
    ///                again. Nothing: the tree could not be run at all; then its modules are given out again.
    /// @return What the engine can drop.
    [[nodiscard]] std::vector<ReleasedDefinition> finished(
        std::string_view session, std::optional<std::vector<typedtree::BindingId>> const& counted, PartEnd end);

    [[nodiscard]] Layer openLayer();

    /// Takes the names of a layer out of scope. The shell calls Engine::leave() itself, before this.
    /// @return What the engine can drop.
    [[nodiscard]] std::vector<ReleasedDefinition> closeLayer(Layer layer);

    /// The names in scope; for completion and for analyze() of the tools. Valid until the next change.
    [[nodiscard]] PromptScope const& scope() const noexcept;

    /// Looks at a line while it is typed. Changes nothing.
    [[nodiscard]] PromptView look(std::string_view source) const;

    /// Reads and checks the part of a line around a place, for completion and hover. Changes nothing. The names of
    /// earlier commands count as in readLine().
    /// @param source The text of the line, as for readLine().
    /// @param position The place, for example that of the cursor.
    /// @param folder The working directory. Imports are looked for there.
    /// @return The part with its types and the places of the whole line, also behind an error or with one.
    ///         Nothing if no part is there, as in an empty line or a comment. `modules` and `imported` hold
    ///         only the sessions whose names the part uses and the modules that it imports.
    [[nodiscard]] std::optional<ExaminedFile> examine(std::string source,
                                                      SourcePosition position,
                                                      std::filesystem::path const& folder) const;

    /// @return The text that a session tree was made of; nothing if it defined nothing and is forgotten, which
    ///         happens in finished() or later.
    [[nodiscard]] std::optional<PromptSource> sourceOf(std::string_view session) const;
};
}
```

```cpp
// src/frontend/prompt/PromptView.hpp, in namespace endo::frontend
enum class HighlightKind : uint8_t { Keyword, Number, String, Operator, Variable, Function, Command, Option,
                                     Type, Case, Comment, Error };
struct Highlight { SourceRange range; HighlightKind kind {}; };

class PromptView
{
  public:
    [[nodiscard]] InputStatus status() const noexcept;
    [[nodiscard]] std::span<Diagnostic const> diagnostics() const noexcept; ///< None if Incomplete.
    [[nodiscard]] std::span<Highlight const> highlights() const noexcept;   ///< In order, without overlaps.
};
```

```cpp
// src/frontend/prompt/PromptScope.hpp, in namespace endo::frontend
struct VisibleName
{
    std::string name;
    NameKind kind {};   ///< Value, Case, Type or Module.
    std::string type;   ///< As text; empty for modules and types.
    Layer layer {};
};
class PromptScope final: public syntax::WordScope
{
  public:
    [[nodiscard]] syntax::WordMeaning meaningOf(std::string_view name) const override;
    [[nodiscard]] std::vector<VisibleName> names() const; ///< Sorted, without those of the library.
};
```

**The loop in the shell:**

```cpp
auto input = frontEnd.readLine(text, folder);      // Ready? Otherwise show diagnostics() and stop
auto end = PartEnd::Succeeded;
while (true)
{
    auto part = input.next(end, workingDirectory());
    if (!part) { show(part.error()); engine.setLastExitCode(1); end = PartEnd::Failed; continue; }
    if (!*part) break;
    show((*part)->notices);
    auto const outcome = engine.run((*part)->tree, (*part)->modules, (*part)->layer);
    end = partEndOf(outcome.kind);
    engine.release(frontEnd.finished((*part)->session, outcome.counted, end));
    runWhatWasAskedFor();                          // source, directory configs: readFile() and the same loop
}
```

**Needed from the runtime session,** beyond its plan. The tree has the rest since f0670e59.

| What | Why |
|---|---|
| `Outcome::counted`, a `std::optional<std::vector<typedtree::BindingId>>` | D7; `Session::definitions()` has the numbers |
| `Outcome::place`, an optional `{ session, file, range }` for a failed check | A check can fail in a function of an earlier line; the file name of all typed lines is `""` |
| `Engine::setLastExitCode(int)` | A part can fail in the checker |
| `Engine::release(std::span<ReleasedDefinition const>)` | D6; memory of long sessions |

**Agreed besides the signatures:**

- The generator hands `Prompt.set` and `Prompt.get` the concrete type. For a union it is the number of the case from 0, in the order of `Natives.endoi`. A test of each side pins this order; a new case comes last.
- **Trust in a config.** `dirconfig allow` calls `configFiles(path)`, gives the result to `definedNames()`, shows the names, marks those that are commands (it knows PATH and its own commands), and stores the SHA-256 over the paths and texts. When the config is loaded, the shell computes the same from `neededFiles()` of the input that it is about to run. If it differs, it asks again. `source` and `.` are errors in a config and in the modules of that list, since the hash does not cover what they run; the runtime refuses them as well, because a function of the user's own modules can call them.
- `endo --engine=isoline --lines`, which reads lines from standard input and does the loop above, is built by the runtime session. So are the tests of `endo -c` with the program itself: `42` shows 42; `println args` with `a b` behind it; `false` ends with 1, `exit 3` with 3, `false; true` with 0, a mistake with 1.

---

## Part A: a line that runs

### Task 1: The interface, and the agreement on it

**Files:** Create `src/frontend/prompt/PromptTypes.hpp`, `src/frontend/prompt/{Prompt,PromptScope,PromptView}.{hpp,cpp}`, `src/frontend/prompt/PromptViewContents.hpp`, `src/frontend/syntax/WordScope.hpp` (its content stands in Task 2), `src/frontend/prompt/Prompt_test.cpp`, `docs/internals/prompt.md`. Modify `mkdocs.yml`, `src/frontend/CMakeLists.txt`.

**Interfaces:** Produces the headers above, exactly as written there, with bodies that know nothing yet: `readLine("")` is `Empty`, any other input is `Faulty` with the diagnostic `not supported yet`, and `examine()` gives nothing.

- [ ] **Step 1: Write the failing test** `[prompt][interface]`: `readLine("", "/")`, `"  "` and `"# a"` give `Empty`; `next(PartEnd::Succeeded, "/")` on them gives an empty optional; `neededFiles()` and `leftOut()` are empty; `configFiles` of a file that does not exist and `definedNames` of an empty list give an error; `finished` and `closeLayer` release nothing; `openLayer()` twice gives two values, neither `Layer::Prompt`; `sourceOf("session:1")` is empty.
- [ ] **Step 2: Run `[interface]`.** Expected: does not compile.
- [ ] **Step 3: Implement the headers and stubs.** The headers come first, in a commit of their own. `PromptInput`, `PromptView` and `PromptFrontEnd` keep their contents behind a `std::unique_ptr` to a private struct, so that later tasks do not change the headers. Write `docs/internals/prompt.md`: the section "Interface between the front end and the shell" and the decisions D1 to D9, as a document of its own. For the signatures it refers to the headers, so that there is no copy that can become wrong.
- [ ] **Step 4: Run `[interface]`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): the interface of the prompt's front end`. Push at once: the runtime session builds against these headers.

**Beside it:** Tasks 2, 15a and 17a.

### Task 17a: Lines that people type

**Files:** Create `src/frontend/testdata/prompt-lines.txt`, `src/frontend/prompt/{PromptCorpus_test.cpp,TestPromptLines.hpp}`; the header has the reader, since the tests of Task 2 use it too.

**Interfaces:** Produces the test of the rules for Tasks 2, 3a and 3b, and `struct CorpusLine { std::string text; std::string expected; std::string scope; };` with `[[nodiscard]] std::vector<CorpusLine> readPromptLines(std::filesystem::path const& file);`.

- [ ] **Step 1: Write the file.** An entry is `> ` and the line (`>> ` for further lines of it), then `=> ` and `nothing`, `command`, `value`, `statement`, `incomplete` or `error: part of the message`; several parts are divided by ` ; `. An error or `incomplete` stands for the whole line, since nothing of it runs then. `statement` is also what starts with a word such as `if` or `match`, though it can have a value. An optional `with: ` in front names definitions such as `let x = 1`. Sources: `tests/shell/`, `tests/session/`, the snippets of `docs/shell/`, at least 100 command lines as they stand in READMEs (`git`, `docker`, `curl`, `find`, `tar`, `ssh`, `make`, `apt`, `brew`, `npm`), every example in D1 to D5, and lines that differ from today's reading: `echo a //b`, an indented second command, `echo "a\nb"`, `1+2`.
- [ ] **Step 2: Check it against a shell.** For each line of a program or a built-in command, compare with what bash does with it. If Endo reads it differently, the expectation is an error. Write the few exceptions of D1 to D3 at the top of the file.
- [ ] **Step 3: Write `readPromptLines` and its test** `[prompt][corpus]`: every entry has a known expectation, and no line is there twice.
- [ ] **Step 4: Run `[corpus]`.** Expected: PASS.
- [ ] **Step 5: Commit** `test(frontend): lines that people type at the prompt`.

**Beside it:** Tasks 1 and 15. Task 2 uses the file.

### Task 2: What a part starts with

**Needs:** the file of Task 17a for Step 4.

**Files:** Create `src/frontend/syntax/PromptStart.{hpp,cpp}`, `PromptStartHints.{hpp,cpp}`, `PromptOperand.{hpp,cpp}` (calculations in words), `PromptText.{hpp,cpp}` (small pieces of a line: words, names, numbers, the end of a part), `PromptStart_test.cpp`, `TestWordScope.hpp`. Modify `src/frontend/catalogue/BuiltinCommands.hpp`.

**Interfaces:** Produces

```cpp
// WordScope.hpp, made by Task 1
// A case of a union counts as Value or Function, and so does a type whose name converts to it, as `i64 x`.
enum class WordKind : uint8_t { Unknown, Value, List, Function, UnitFunction, VariadicFunction, Module, Type };
enum class WordOrigin : uint8_t { User, Library };
struct WordMeaning { WordKind kind {}; WordOrigin origin {}; };
class WordScope { public: virtual ~WordScope() = default;
    [[nodiscard]] virtual WordMeaning meaningOf(std::string_view name) const = 0; };

// PromptStart.hpp
enum class StartKind : uint8_t { Nothing, Construct, Command, Value, UnitCall, VariadicCall, StructuredList,
                                 Assignment, Variables, Export, Exit, Truth, Ambiguous };
struct PromptStart
{
    StartKind kind {};
    std::string message; ///< For Ambiguous: what is wrong.
    std::string hint;    ///< For Ambiguous: how to write each reading.
};
/// @param text The source from the first character of the part to the end of the line.
[[nodiscard]] PromptStart classifyStart(std::string_view text, WordScope const& scope);
```

and in `BuiltinCommands.hpp`: `inline constexpr auto ProgramsNamedLikeFunctions = std::to_array<std::string_view>({ "env", "fold", "join", "last", "split", "sum", "time", "zip" });`

- [ ] **Step 1: Write the failing tests** `[prompt][start]` as one table of text, scope and `StartKind`. The scope of the test has the values `x`, `y`, `test`, the function `greet`, the unit function `now2`, the variadic `ll`, and the function `git`:

  | Text | Kind |
  |---|---|
  | `ls -la`, `7z x a.zip`, `git-lfs pull`, `seq 1 5`, `open Documents`, `module load gcc`, `./a.sh`, `"/opt/my app/run" --all`, `"a" \| cat` | `Command` |
  | `sort file`, `time make`, `zip -r a.zip d`, `env`, `env -i sh`, `which "git"` | `Command` |
  | `1+2`, `3*x`, `2 * 3`, `exec "ls" ["-l"]` | `Value` |
  | `192.168.0.1`, `2048-cli`, `2to3 f`, `log show` | `Command` |
  | `env "HOME"`, `(sort xs)`, `println "a"`, `5MB`, `"a"`, `"a" \|> length`, `-5`, `x`, `x + 1`, `x+1`, `x-1`, `x.length`, `greet "a"`, `git "a"` | `Value` |
  | `now2`, `now2 \|> println` | `UnitCall` |
  | `ll -a src/*.cpp`, `ll` | `VariadicCall` |
  | `ls \|> length`, `ls src \|> length`, `ps \|> length`, `ls`, `ls src`, `ps` | `StructuredList` |
  | `ls -la`, `ls *.cpp`, `ls \| wc -l`, `ls > files.txt`, `ps aux` | `Command` |
  | `ls \| cat \|> length` | `Command` |
  | `x <- 3`, `foo <- 3` | `Assignment` |
  | `A=1 make`, `A=1` | `Variables` |
  | `let a = 1`, `type P = { a: i64 }`, `seq { yield 1 }`, `import Tools.Text`, `for i in xs do` | `Construct` |
  | `true`, `false` | `Truth`; `true \|> not` is `Value` |
  | `test -f a`, `x \| cat`, `x/y`, `x = 3`, `sort xs`, `head [1; 2]` | `Ambiguous` |

  The hint for `test -f a` contains `& test -f a`; for `x | cat` it contains `cat <<< (x)`; for `x/y` both `x / y` and `./x/y`; for `sort xs`, where `xs` is a list, `(sort xs)`.

  A second test goes over `Catalogue::builtIn().functions()`: each unqualified name that is also in a constant list of the POSIX utilities and GNU coreutils in the test is a built-in command or in `ProgramsNamedLikeFunctions`. So a new library function cannot take a program away unnoticed.
- [ ] **Step 2: Run `[start]`.** Expected: does not compile.
- [ ] **Step 3: Implement** the table of D2 as a `constexpr` array of rows `{ matches, kind }`, tried in order. Rows 2 and 16 (dropped syntax, foreign commands) come with Task 12.
- [ ] **Step 4: Run `[start]`,** and the test of the corpus that compares its first column with `classifyStart()` for lines with one part. Expected: PASS, but for lines with `error:`.
- [ ] **Step 5: Commit** `feat(frontend): tell commands from values at the prompt`.

**Beside it:** Tasks 1 and 15.

### Task 3a: A line and its parts

**Files:** Create `src/frontend/syntax/{PromptLine.hpp,PromptLine.cpp,ParserPrompt.cpp,PromptLine_test.cpp}`. Modify `Parser.hpp`, `Parser.cpp`, `ParserExpr.cpp` (the operators `&&` and `||` only), `ParserCommand.cpp` (a command that starts without `&`, and what ends one).

**Interfaces:** Consumes Task 2. Produces

```cpp
enum class Dialect : uint8_t { File, Prompt };
enum class Joiner : uint8_t { Always, IfSucceeded, IfFailed };
enum class PartRole : uint8_t { Statement, Value, Truth }; ///< Value: a bare expression or command.
enum class Deciding : uint8_t { No, Yes };                 ///< Whether `&&` or `||` follows.
enum class NameChange : uint8_t { None, Possible };        ///< Possible: `cd`, `source`, `.`, `dirconfig`.
struct LinePart
{
    Joiner joiner {};
    PartRole role {};
    Deciding deciding {};
    NameChange nameChange {};
    SourceRange range;
    File file; ///< With one statement.
};
struct ParsedLine
{
    std::vector<LinePart> parts;
    bool isIncomplete = false; ///< Whether more text is needed. The diagnostics then say why.
};
[[nodiscard]] ParsedLine parseLine(std::string source, WordScope const& scope, Diagnostics& diagnostics);
/// @return The source with everything in front of a place replaced by blanks, line breaks kept.
[[nodiscard]] std::string sourceFrom(std::string_view source, SourceRange const& place);
```

- [ ] **Step 1: Write the failing tests** `[prompt][line]`, with the printer of `syntax/Printer.hpp`:
  - `ls | head -n 3 && echo done` has two parts, both `Value`, the second `IfSucceeded`. The first prints like `& ls | head -n 3` in a file.
  - `a; b || c` has the joiners `Always`, `Always`, `IfFailed`; two lines give two parts; a line that begins with `|` or `|>` continues.
  - `echo one` with an indented `echo two` below has two parts; `let f x =` with an indented `x + 1` below has one, and so has `if x then` with its branches on lines of their own.
  - `x > 3 && echo big` has two parts, the first with `Deciding::Yes`; `x > 3 && y > 4` has one.
  - `let x = 1` is a `Statement`; `1+2` is a `Value`.
  - `""`, `"   "`, `"# a"` give no part and no diagnostic.
  - Incomplete: `ls |`, `a &&`, `let x =`, `(1 +`, `"abc`, `if x then`, `[1; 2`. Not incomplete: `)`, `let = 3`, `ls | | cat`.
  - `let x = git status` is an error whose hint contains `(& git status)?`.
  - `sourceFrom("a; b", …)` of the second part is `"   b"`, and its range is the same after parsing again.
  - A command without `&` in a file is still the error it was.
- [ ] **Step 2: Run `[line]`.** Expected: does not compile.
- [ ] **Step 3: Implement.** `Parser` gets a constructor with `Dialect` and `WordScope const*`. In the dialect of the prompt, `parsePart()` calls `classifyStart()` on `restOfLine()`. `&&` and `||` at the top level of a part end it if `classifyStart()` of the text behind them says `Command`, `StructuredList`, `Variables`, `Export`, `Exit`, `Truth` or `Ambiguous`, which shows its error. `UnitCall` and `VariadicCall` do so only outside of the value of a `let` or `<-`. They never do in the body of a function with parameters, a branch, a loop or brackets, since the scope of a line does not know the names there. After an error, the last part is the faulty one. `isIncomplete` is set if the first error is at `Token::EndOfInput`, or is an unclosed string or comment.
- [ ] **Step 4: Run `[line]`, then all of `test-endo-frontend`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): read a line of the prompt as a list of parts`.

**Beside it:** Tasks 4 and 15.

### Task 3b: Words, strings and rewritten calls at the prompt

**Files:** Create `src/frontend/syntax/PromptWords.{hpp,cpp}`, `PromptWords_test.cpp`. Modify `Syntax.hpp`, `Command.hpp`, `Resolver.cpp`, `Inferrer*.cpp` and the lowering (the two new nodes only), `TokenCursor.{hpp,cpp}`, `ParserCommand.cpp` (`parseWordPart`, `checkComment`), `ParserPrompt.cpp`.

**Interfaces:** Consumes Task 3a. Produces what Tasks 7, 8 and 9 build on, so that they do not wait for each other:

```cpp
// Syntax.hpp: refers to a built-in function, whatever the program defines. Only the parser's rewriting makes it.
struct BuiltinName { std::string name; };
// Command.hpp: in WordPartKind
Expansion, ///< Text that is known only when the command runs; `value` is an expression of type `str`.

// TokenCursor.hpp
/// The text between the quotes, as it is written.
struct RawString { std::string text; SourceRange range; ///< Without the quotes.
};
/// Takes a `"…"` in a command of the prompt. Skips `\` with what follows, and `$(…)` with its own strings.
/// @return The text; nothing if it is not closed.
[[nodiscard]] std::optional<RawString> takeQuoted();

// PromptWords.hpp
enum class ExpansionPlace : uint8_t { DoubleQuotes, HereDocument };
/// One thing that is special in a text. Task 7 adds the rows for `$`, Task 9 those for `\`.
struct ExpansionRule
{
    std::string_view start;
    /// Reads it. @return The number of bytes that it takes; 0 if it is plain text after all.
    std::size_t (Parser::*read)(std::string_view rest, ExpansionPlace place, SourceRange range,
                                std::vector<ExprPtr>& parts);
};
// Parser: makes a StringLit, or an Interpolation if there are expansions in it.
[[nodiscard]] ExprPtr expandText(RawString const& raw, ExpansionPlace place);
```

- [ ] **Step 1: Write the failing tests** `[prompt][calls]`:
  - Review Focus 2: each of the six lines gives the arguments exactly as written.
  - `echo a //b` and `ls //server/share` have the words as arguments; `echo a # b` has one; `echo a#b` has `a#b`.
  - `now2` prints like `now2 ()`; `cmd |> f` like `(& cmd)? |> f`; `ls src |> length` like `(ls "src")? |> length`, and the `ls` in it is the built-in one also after `let ls ...a = & exa ...a` in a file with this name.
  - `echo "a\nb"` and `grep "\.c" f` keep the `\`. `echo "a` is incomplete.
  - In a file, `& echo a //b` is the error it was.
- [ ] **Step 2: Run `[calls]`.** Expected: does not compile.
- [ ] **Step 3: Implement.** The table of `ExpansionRule` is empty. `Resolver` turns `BuiltinName` into a `BuiltinRef` without a search.
- [ ] **Step 4: Run `[calls]`, then the whole target, and the corpus of Task 17a as far as its lines need no later task.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): words of commands at the prompt`. Tell the runtime session, which goes on with Tasks 8 and 9.

**Beside it:** Tasks 4 and 15.

### Task 4: Names of earlier commands

**Files:** Modify `src/frontend/prompt/PromptScope.{hpp,cpp}`, `src/frontend/check/{Resolver,NameLookup,Modules}.{hpp,cpp}`, `InferrerImport.cpp`. Create `src/frontend/prompt/PromptScope_test.cpp`.

**Interfaces:** Produces

```cpp
// Modules.hpp: in ModuleValue
bool isMutable = false; ///< Whether later commands can assign to it. Only values of a session.

// PromptScope
explicit PromptScope(Catalogue const& catalogue);
/// What a tree holds on to, see D6, "What is released".
struct SessionUses
{
    std::set<ReleasedDefinition> imports; ///< What of other sessions stands in its `uses`.
    /// The exported names that another function or lambda of the tree refers to, or that are a `let use`.
    std::set<std::string, std::less<>> kept;
};
[[nodiscard]] SessionUses usesOf(typedtree::Tree const& tree);

/// Adds what a session defines.
/// @param counted The names that count, as exportNamesOf() and ModuleInterface::values have them.
/// @return What can be released now.
[[nodiscard]] std::vector<ReleasedDefinition> define(std::shared_ptr<ModuleInterface const> const& session,
                                                     std::span<std::string const> counted,
                                                     SessionUses uses, Layer layer);
[[nodiscard]] std::vector<ReleasedDefinition> close(Layer layer);
[[nodiscard]] NameTable const& table() const noexcept; ///< The visible names, with their targets.
[[nodiscard]] ModuleExports exportsFor(ResolvedFile const& file) const; ///< The sessions that it uses.

// Resolver.hpp: one more parameter at the end of resolve()
NameTable const* earlier = nullptr ///< Names of earlier commands: behind the file's own, before the built-in ones.
```

- [ ] **Step 1: Write the failing tests** `[prompt][scope]`:
  - Session 1 defines `x: i64`, session 2 defines `x: str`: `x` resolves to `ImportRef { "session:2", "x" }`, and its type is `str`.
  - A layer defines `x` over it; after `close(layer)` it is session 2 again. What session 3 defines in `Layer::Prompt` while the layer is open stays after it is closed.
  - A name that does not count is not visible, and the older one is.
  - `x <- 5` resolves if `x` is mutable, and gives today's error for an assignment if not.
  - A misspelt name of an earlier command is suggested.
  - `meaningOf`: `UnitFunction` for `unit -> str`, `VariadicFunction` for one with `...rest`, `Function` for a value whose type is a function, `Library` as the origin of `println`.
  - **Released:** `let t = 1` three times, where `let f () = t` stands behind the first: the third gives `{ "session:3", "t" }`, and the first is never released.
  - `let x = 1` and `let f () = x` in one session, then a later `let x = 2`: nothing is released, since `f` still needs the first `x`.
  - A definition in the prompt's layer that a config hides is not released. After `close` the config's own is, if no other tree uses it. A `let use` and a type never are. Nothing is released twice.
  - A session with two bindings `x` has the names `x` and `x:2`; the second is visible, the first released.
  - A file resolved without `earlier` sees none of this.
- [ ] **Step 2: Run `[scope]`.** Expected: does not compile.
- [ ] **Step 3: Implement.** Keep for each name the list of its definitions, newest last, and update the table only for names that change. Sessions stand in `ModuleExports` under their own name, which no import can have. The tests build small trees with `TestTree.hpp`.
- [ ] **Step 4: Run `[scope]`, then the whole target.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): names of earlier commands, in layers`.

**Beside it:** Tasks 3a, 3b and 15. All but 3a touch `Resolver.cpp`, at different places.

### Task 5: A part becomes a tree

**Files:** Create `src/frontend/prompt/PromptCheck.{hpp,cpp}`, `PromptCheck_test.cpp`, `src/frontend/prompt/TestPrompt.hpp`, `src/frontend/check/LowererPrompt.cpp`. Modify `Lowering.{hpp,cpp}`, `Lowerer.hpp`, `LowererTop.cpp`, `RuleUnused.cpp`, `RuleParts.hpp`.

**Needs:** version 4 of the tree and the lowering of commands (C2).

**Interfaces:** Consumes Tasks 3b and 4, `infer`, `checkExhaustiveness`, `checkRules`. Produces

```cpp
struct SessionPart               ///< Also a parameter of lower() and checkRules(): null for files.
{
    std::string session;         ///< "session:17"
    syntax::PartRole role {};
    syntax::Deciding deciding {};
};
struct CheckedPart
{
    std::optional<typedtree::Tree> tree;             ///< Absent after an error.
    std::shared_ptr<ModuleInterface const> interface;///< What later commands can use, by the names of exportNamesOf().
    SessionUses uses;                                ///< Taken before the tree is given out.
    std::vector<Diagnostic> diagnostics;
};
[[nodiscard]] CheckedPart checkPart(syntax::File file, SessionPart const& part, PromptScope const& scope,
                                    Catalogue const& catalogue, ModuleExports const& imported);
```

`TestPrompt.hpp` has `class PromptRunner`: `std::string run(std::string_view line)` returns the text of all trees or the messages. It acts as if every part succeeds, or ends as a list given before says.

- [ ] **Step 1: Write the failing tests** `[prompt][tree]`; each tree passes `validate` and `fromText(toText(tree))`:
  - `let x = 1`: `(tree 4 "" session "session:1"`, and `x` has `outlivesCommand`.
  - `x + 1` behind it: `(import "session:1" "x")` under `uses`, and `Prompt.show` around the sum.
  - `let mut n = 0`, `n <- 5`: the second has `assign` to the import, whose entry has `mutable`.
  - `ls | head -n 3 && echo done`: the first tree is a `match` with `exitWith function`, as the same command in a script.
  - `x > 3 && echo big`: the first tree leaves with an `Error` of code 1 and an empty message if the value is false, and has no `Prompt.show`.
  - `true` has an empty `main`; `false` leaves with code 1.
  - One test for each row of the table of bare values in D8; `42` alone has `Prompt.show`, as for `endo -c '42'`; `args` works.
  - `f` with a parameter: the error `'f' needs an argument: i64 -> i64`.
  - `let mut xs = []`: an error whose hint contains `let mut xs: list<`. A `match` that is not exhaustive is an error as in files.
  - `env "HOME" && ls`: the error of D1 with the type `option<str>`.
  - `x > 3 && println "big"`: an error whose hint is `if x > 3 then println "big"`.
  - `private let x = 1`: an error.
- [ ] **Step 2: Run `[tree]`.** Expected: does not compile.
- [ ] **Step 3: Implement.** `lowerBareValue()` in `LowererPrompt.cpp` goes by a table from the form of the type to its effect.
- [ ] **Step 4: Run `[tree]`, then the whole target.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): lower a part of a line to a session tree`.

**Beside it:** nothing; Tasks 6, 7 and 15 build on it.

### Task 6: The front end as a whole — first milestone

**Files:** Modify `src/frontend/prompt/Prompt.{hpp,cpp}`, `Prompt_test.cpp`.

**Interfaces:** Consumes everything above. Produces the working `PromptFrontEnd` of Task 1 for typed lines without imports.

- [ ] **Step 1: Write the failing tests** `[prompt][input]`:
  - The two lines of the milestone, `ls | head -n 3 && echo done`, and `let x = 1` followed by `x + 1`, give their trees through `readLine`, `next` and `finished`.
  - `a && b || c`: after `Failed` for `a`, `next` gives `c`; after `Succeeded` for `a` and `b` it gives nothing. `a; b` gives `b` after `Failed`. After `Stopped` it gives nothing.
  - `echo a; let y = (1 +)` is `Faulty`, and `next` gives nothing.
  - `let y = 1; y + 1` is `Ready`: the first check knows the names of the parts before.
  - Review Focus 3: with `x` defined, `false && let x = 2; x`: `next` gives the error of D7, and the older `x` is what later lines see.
  - `finished` without a list, or with an empty one: the names of the part are not visible. With `counted` of the first of two bindings, only that one is.
  - `sourceOf` knows the tree of a part that just ran and defined nothing, until `finished` is called.
  - `finished` returns what `PromptScope::define` releases. A definition that the next part of the same line uses is not released.
  - Names: no two parts have the same `session`, also after a faulty line.
- [ ] **Step 2: Run `[input]`.** Expected: FAIL, `not supported yet`.
- [ ] **Step 3: Implement.** `readLine` goes part by part, since `parseLine` reads all parts with the names from before the line: it takes the first part, adds its names to a copy of the scope as if they counted, and reads `sourceFrom` the place of the second one. Only an error in the first part counts. It keeps no trees. `next` parses `sourceFrom(source, place of the next part)` again, checks and lowers it. If a name resolves to a session of this line that did not run, it gives the error.
- [ ] **Step 4: Run `[input]`, then the whole target.** Expected: PASS.
- [ ] **Step 5: See it run.** The runtime session has `--lines`: `printf 'let x = 1\nx + 1\nls | head -n 3 && echo done\n' | endo --engine=isoline --lines` prints `2`, up to three names and `done`. If it is not there yet, give it the trees of Step 1 as files and say so in the report.
- [ ] **Step 6: Commit** `feat(frontend): run lines of the prompt`.

**Beside it:** Tasks 7 and 15.

## Part B: the syntax of the shell

### Task 7: Variables and substitutions

**Files:** Modify `PromptWords.cpp`, `ParserCommand.cpp` (`parseWordPart`), `ParserLiteral.cpp`, `ParserError.cpp` (which tokens are foreign, by dialect), `src/frontend/check/InferrerCommand.cpp`. Create `src/frontend/syntax/PromptVariables_test.cpp`.

**Interfaces:** Consumes Task 3b. Produces the rows `$NAME` to `$(command)` of D3, and the rows of `ExpansionRule` for `$`. The rewriting: `$NAME` is `(env "NAME" ?| "")`, `$(cmd)` is `(& cmd)?`, `$?` is `Prompt.lastExitCode`, `$NAME` as a whole word is a splat of no or one element, `$(cmd)` as a whole word is `...(Prompt.words (& cmd)?)`; all built-in names are `BuiltinName`.

- [ ] **Step 1: Write the failing tests** `[prompt][words]`:
  - `echo $HOME/bin`, `echo "$HOME/bin"`, `echo ${A}b`, `echo $USER:$HOME`: one argument each, with the parts in order.
  - `ls $OPTS` has an argument of type `list<str>`; `ls "$OPTS"` one of type `str`.
  - `kill $(pidof x)` uses `Prompt.words`; `echo "a $(date) b"` does not.
  - `$(git rev-parse HEAD)` alone runs and shows the text; `$(a && b)` is an error.
  - `$? + 1` is of type `i64`; `echo $?` compiles.
  - `let dir = $HOME`, `println "$HOME"` and `if $USER == "root" then println "r"` work.
  - After `let name = "a"`, `echo $name` is an error whose hint contains `(name)` and `(env "name")`; after `let export NAME = "a"`, `echo $NAME` works.
  - `echo 'a $b'` and `echo a$` contain the text as it is. With Task 8 in the branch: `cat <<EOF` with `a $HOME` below has the variable in its input.
  - In a file, `& echo $HOME` is still the error it was.
- [ ] **Step 2: Run `[words]`.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run `[words]`, then the whole target.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): variables and substitutions at the prompt`.

**Beside it:** Tasks 6, 8, 9 and 15.

### Task 8: Here-documents and here-strings (runtime session)

**Needs:** Task 3b.

**Files:** Create `src/frontend/syntax/HereDocument.{hpp,cpp}`, `HereDocument_test.cpp`. Modify `Command.hpp` (`ExprPtr input` in `CommandExpr`, null if there is none), `TokenCursor.{hpp,cpp}`, `ParserCommand.cpp` (`parseRedirect`), `InferrerCommand.cpp`, the lowering of commands (`input`).

**Interfaces:** Consumes `RawString`, `expandText` and `ExpansionPlace::HereDocument`. Produces

```cpp
// HereDocument.hpp
enum class TabHandling : uint8_t { Keep, Remove };         ///< Remove: `<<-`
enum class HereExpansion : uint8_t { Expanded, Literal };  ///< Literal: the delimiter has quotes.
struct HereDelimiter { std::string text; HereExpansion expansion {}; TabHandling tabs {}; };
// TokenCursor: takes the lines below the current one out of the source, up to the delimiter.
// @return Their text with all line breaks as line feeds; nothing if the delimiter does not come.
[[nodiscard]] std::optional<RawString> takeHereDocument(HereDelimiter const& delimiter);
// Command.hpp, in CommandExpr
ExprPtr input; ///< What the first stage reads, a `str`; null if there is nothing. Also in `Children`.
```

A here-string is its word with a line feed behind it. The lowering writes `(input @range …)` with the range of the operator and its word.

- [ ] **Step 1: Write the failing tests** `[prompt][here]`:
  - `cat <<EOF`, `a $HOME`, `EOF`: the command has an `input`. As long as Task 7 is not in the branch, its text is `a $HOME` and a line feed.
  - With `<<'EOF'` the text is `a $HOME`. `<<-EOF` removes tabs, also in front of the delimiter, but no blanks.
  - `cat <<EOF | grep a && echo b` with its lines below has two parts, and the text belongs to `cat`.
  - `cat <<EOF` without its end is incomplete, not faulty.
  - `cat <<< "a b"` and `cat <<< (x)` give the text and a line break.
  - `a | cat <<EOF`, `cat <<A <<B` and `cat < f <<EOF` are errors.
  - Review Focus 5: the block of the first test with CRLF, a tab in front of a line and `echo a \` with `b` below gives the same syntax as with plain line ends, but for the tab in the text.
  - A session file typed as in the first test, once Task 5 is in the branch: its tree has `input` and passes `validate`.
  - In a file, `<<` is still the error it was.
- [ ] **Step 2: Run `[here]`.** Expected: FAIL.
- [ ] **Step 3: Implement.** What is special in the text comes from the rows of `ExpansionRule`, which Tasks 7 and 9 add; do not read `$` here.
- [ ] **Step 4: Run `[here]`, then the whole target.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): here-documents at the prompt`.

**Beside it:** all but Task 9.

### Task 9: Backslashes, quotes and `>&2` in commands (runtime session)

**Needs:** Task 3b.

**Files:** Modify `CommandWord.{hpp,cpp}`, `ParserCommand.cpp` (`checkBareWord`, `RedirectInfos`), `PromptWords.cpp` (the rows for `\`), `TokenCursor.cpp` (a word goes on behind `\ `), `Command.hpp`, the lowering of redirects. Create `src/frontend/syntax/PromptEscape_test.cpp`.

**Interfaces:** Consumes `ExpansionRule`. Produces

```cpp
[[nodiscard]] std::optional<WordMistake> findWordMistake(std::string_view text, WordPosition position, Dialect dialect);
[[nodiscard]] std::vector<WordPart> splitWord(std::string_view text, SourceRange range, WordPosition position, Dialect dialect);
// Command.hpp, in RedirectKind: `>&2` and `1>&2`. No target. Becomes typedtree's OutputToErrors; an error in files.
OutputToErrors,
```

In `DoubleQuotes`, `\` counts in front of `$`, `` ` ``, `"`, `\` and a line end; in `HereDocument` the same without `"`. A line end behind `\` disappears. `Dialect` moves from `PromptLine.hpp` to a header of its own, `Dialect.hpp`, if the includes need it.

- [ ] **Step 1: Write the failing tests** `[prompt][escape]`: `cat My\ Files/a.txt` has one argument `My Files/a.txt`; `find . -name \*.cpp -exec rm {} \;` has `*.cpp` as text, `{}` and `;`; `echo \$HOME` gives `$HOME`; `echo \d` is an error; `cd C:\Users` keeps its text; `grep "\.cpp$" f`, `grep "a\|b" f` and `echo "a\nb"` keep their `\`; `echo "\$5 \"a\" \\"` gives `$5 "a" \`; `println "a\n"` has a line feed and `println "\d"` is the error of files; `echo a >&2` and `echo a 1>&2` have the redirect, and `& echo a >&2` in a file is an error; `\` at the end of a line joins the lines, and at the end of the input it is incomplete.
- [ ] **Step 2: Run `[escape]`.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run `[escape]`, then the whole target.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): backslashes at the prompt`.

**Beside it:** all but Task 8.

### Task 10: `export`, variables of a command, background and the shell's own commands

**Files:** Modify `ParserPrompt.cpp`, `Command.hpp` (`isBackground` in `CommandExpr`), `InferrerCommand.cpp`, `LowererPrompt.cpp`, `BuiltinCommands.hpp` (`CommandPlacement { Anywhere, OnlyStage }` for each row). Create `src/frontend/prompt/PromptCommands_test.cpp`.

**Interfaces:** Consumes Tasks 6 and 7. Produces D4. The table of commands says for each prompt command whether it is the only stage; a test compares the names with `typedtree::isPromptCommand()`.

- [ ] **Step 1: Write the failing tests** `[prompt][commands]`:
  - `A=1 B="x y" make` equals `& { A = "1"; B = "x y" } make`; `A=$HOME/x make` works; `LC_ALL=C sort f` is an error whose hint contains `"sort" f`.
  - `export A=1 B=$HOME` has two calls of `Env.set`; `export P=~/bin:~/x` uses `Command.home` twice; `export A=*.c` has the text `*.c`; `export A` and `export` are errors with their hints.
  - `exit 3` calls `exit`; `exit` calls it with `Prompt.lastExitCode`.
  - `sleep 9 &` has `background`; `sleep 9 & echo a` has two parts; `a && b &`, `a | (lines) &` and `ll &` are errors.
  - `jobs | cat` works; `fg | cat` and `source a.endo | cat` are errors.
  - `source venv/bin/activate` is an error whose hint contains `source-env`; `source $F` is accepted.
  - `agent_model <- "x"` is one warning with status `Ready`; its tree has an empty `main`.
  - `& jobs` in a file is still an error. In a session file, `& bind` and `& source-env` are errors that name `Shell.bind` and `Shell.loadEnvironment`. `& set-user-var` is allowed in every file (R96), as is `Shell.setUserVariable`.
- [ ] **Step 2: Run `[commands]`.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run `[commands]`, then the whole target.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): export, jobs and other commands of the prompt`.

**Beside it:** Tasks 8, 9, 13 and 15.

### Task 11: Aliases: functions with `...rest` take words

**Files:** Modify `ParserPrompt.cpp`, `LowererPrompt.cpp`. Create `src/frontend/prompt/PromptAlias_test.cpp`.

**Interfaces:** Consumes `StartKind::VariadicCall`. A call with words becomes a call with the fixed arguments as `str` and one list: `concat` of the single words and of `(Prompt.expand pattern)?`.

- [ ] **Step 1: Write the failing tests** `[prompt][alias]`, after `let ll ...args = & exa -l ...args`:
  - `ll`, `ll -a src` and `ll "a b" $HOME` pass no, two and two elements.
  - `ll *.cpp` uses `Prompt.expand`; `ll '*.cpp'` does not.
  - `ll -a && echo b`: the `Error` of the function decides, and `Ok ()` is not shown.
  - `ll | grep a` and `ll > f` are errors; the hint contains `& exa -l`.
  - After `let at dir ...rest = & ls (dir) ...rest`, `at src -a` passes `src` and one element. A fixed parameter of another type than `str` is an error that names it.
  - `let ls ...args = & exa ...args`, then `ls -a`: calls the function, and `& ls -a` runs the command.
- [ ] **Step 2: Run `[alias]`.** Expected: FAIL.
- [ ] **Step 3: Implement.** The hint takes the first stage of the body if the body is one command.
- [ ] **Step 4: Run `[alias]`, then the whole target.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): words as arguments of aliases`.

**Beside it:** Tasks 12, 13 and 15.

### Task 12: What is dropped

**Files:** Create `src/frontend/syntax/DroppedSyntax.{hpp,cpp}`, `src/frontend/catalogue/ForeignCommands.hpp`, `DroppedSyntax_test.cpp`. Modify `PromptStart.cpp` (rows 2 and 16), `ParserError.cpp`, `ParserCommand.cpp` and `ParserCommandError.cpp` (messages only).

**Interfaces:** Produces `struct DroppedSyntax { std::string_view start; std::string_view message; std::string_view hint; };` `[[nodiscard]] DroppedSyntax const* findDropped(std::string_view text) noexcept;`, and in `ForeignCommands.hpp` `struct ForeignCommand { std::string_view name; std::string_view hint; };` with `[[nodiscard]] constexpr ForeignCommand const* findForeignCommand(std::string_view name) noexcept;`

**From the review of Task 2:** `[ "$HOME" ]` has no option and no `=`, so the row of D5 for `[ … ]` does not catch it. It would show a list; in a shell it is a test. A `[` with a blank behind it, a single string or variable and ` ]` needs the error, too.

- [ ] **Step 1: Write the failing tests** `[prompt][dropped]`: one line for each row of the first table of D5 and for each name of the second, with a part of its hint. Review Focus 4: `umask 077`, `& umask 077`, `ls | command cat` and `alias a=b` are errors; `"umask" 077` is a command; after `let alias x = x`, `alias 3` is a call. A constant in the test lists all built-in commands of bash 5 and zsh 5.9 (`compgen -b`, `print ${(k)builtins}`). Each is a command of Endo, in one of the two tables, a construct, or in a list of the test with a reason, so none is forgotten. `if [ -f a ]; then echo b; fi` gives one error, not several. `[1; 2]`, `[ x ]` and `if x then println "a"` are not affected. No message of the parser contains "only available at the prompt" for something in D5; the test goes over the tables.
- [ ] **Step 2: Run `[dropped]`.** Expected: FAIL.
- [ ] **Step 3: Implement.** Update the expected messages in `tests-strict/errors/` for the changed texts.
- [ ] **Step 4: Run `[dropped]`, then the whole target.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): name the replacement for dropped shell syntax`.

**Beside it:** Tasks 8, 9, 11, 13, 14 and 15.

## Part C: definitions that live on

### Task 13: Types, modules and resources across lines

**Files:** Create `src/frontend/prompt/SessionModules.{hpp,cpp}`, `src/frontend/check/ModuleCheck.{hpp,cpp}`, `src/frontend/prompt/PromptTypes_test.cpp`. Modify `PromptScope.{hpp,cpp}`, `PromptCheck.{hpp,cpp}`, `Checker.{hpp,cpp}`, `ImportGraph.{hpp,cpp}`, `TypeErrors.cpp`.

**Interfaces:** Produces

```cpp
/// Where a file is imported from.
enum class ImportOrigin : uint8_t
{
    Typed, ///< A typed line: the module folders first, then the working directory.
    File,  ///< A session file: its own folder first.
};

/// The modules of a program that goes on, such as the prompt: each file is read once and keeps its name.
class SessionModules
{
  public:
    SessionModules(Catalogue const& catalogue, core::platform::FileSystem const& files,
                   std::vector<std::filesystem::path> folders);
    struct Loaded
    {
        ModuleExports imported;
        std::vector<NeededFile> files;       ///< All modules that it needs, directly or not.
        std::vector<Diagnostic> diagnostics; ///< Errors of the import lines and of the modules.
        std::vector<Diagnostic> notices;     ///< Where a module was found; that a file is different now.
    };
    /// Loads and checks what a file imports. Keeps nothing of modules that were not given out.
    /// @param place For Typed the working directory; for File the path of the file.
    [[nodiscard]] Loaded load(syntax::File const& file, std::filesystem::path const& place, ImportOrigin origin);
    /// Gives out the trees that a part needs and that were not given out before, dependencies first. From now
    /// on these modules are kept as they are.
    [[nodiscard]] std::vector<typedtree::Tree> giveOut(ModuleExports const& imported);
    /// The trees could not be run: the modules are given out again.
    void forget(std::span<std::string const> modules);
};
```

- [ ] **Step 1: Write the failing tests** `[prompt][types]`:
  - `type P = { a: i64 }`, `let p = { a = 1 }`, `p.a`: the type is `(named "session:1" "P")` in all trees.
  - `type P` again: `let q: P = p` is an error with `P (defined earlier)` and without `session:`.
  - The cases of a union work in a `match` two lines later. A generic function keeps its limits.
  - `import Text` on one line, `Text.trimAll "a"` and `open Text` on the next: the module's tree comes once, with the first part. After `finished` without a list it comes again; after `finished` with an empty list it does not.
  - `cd project; import Text`: the folder that `next` gets for the second part counts.
  - A `Text` in a module folder wins over one in the working directory. One from the working directory gives one notice with its path, and none the second time.
  - `import Text` in two folders with two files gives two modules with different names.
  - A file that changes after it was given out is not read again, and gives one notice in all. One with a mistake is read again at the next import, and so is one that was read but never given out. A module file that is created after the first `import` failed is found.
  - `let use f = (File.open "a" "r")?` has `outlivesCommand` and an entry in `cleanup`; `f` can be used later.
  - A property with `get` and `set` can be read and assigned to on later lines.
- [ ] **Step 2: Run `[types]`.** Expected: FAIL.
- [ ] **Step 3: Implement.** What `Checker` does for one module (`checkModule`, and the steps from the resolver to the rules) moves to `ModuleCheck.hpp`, and both classes use it. `loadImports` gets one more parameter, the names that are taken, by canonical path. A new `FileModuleSource` is made for each `load`, since one remembers what is in a folder. For `Typed`, a small `ModuleSource` around it asks for each module folder before the working directory.
- [ ] **Step 4: Run `[types]`, then the whole target.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): types and modules across lines`.

**Beside it:** Tasks 7 to 12 and 15.

### Task 14: Session files, layers, and names that change within a line

**Files:** Modify `Prompt.{hpp,cpp}`, `PromptCheck.{hpp,cpp}`. Create `src/frontend/prompt/SessionFile_test.cpp`.

**Interfaces:** Consumes Tasks 10 and 13. Produces `readFile`, `openLayer`, `closeLayer`, `configFiles`, `definedNames`, `neededFiles`, `leftOut`, and `next` as described in D1.

- [ ] **Step 1: Write the failing tests** `[prompt][files]`:
  - `init.endo` with `let ll ...args = …` and `let export EDITOR = "nvim"`: one part with the file's name in the tree; `ll` works on the next line. A command without `&` in it is the error of files.
  - `private let a = 1` and `let f () = a` in it: `a` is not visible, `f` is, and both have `outlivesCommand`.
  - A failure after the first of two definitions: `init.endo` keeps the first. A config keeps nothing, and what it would have hidden is visible.
  - A config hides `x`; after `closeLayer` the old `x` is there. The same with two configs, closed in both orders. After `closeLayer` and loading again, the config's `x` is the newest.
  - **Mistakes.** `init.endo` with `let a = 1 +`, `let b = a`, `let export EDITOR = "vi"`: `Ready`, one tree with the last statement, `leftOut()` has the first as `Faulty` and the second as `NeedsFaulty`, each with a message. The same with a type error, with a faulty `import` whose names are used, and with a faulty second `let x`, behind which uses of `x` are left out although the first is fine. If nothing is left, `Faulty`.
  - A completer and a sourced file with a mistake are `Faulty`. `agent_model <- "x"` in `init.endo` is a warning and nothing is left out.
  - `definedNames` of a config with `let ls ...a = …`, `private let k = 1`, `let export A = "x"`, `type P = …` has `ls` (Function, `list<str> -> result<unit, Error>`), `A` (Value and EnvironmentVariable) and `P`, but not `k`. A statement with a mistake adds no name.
  - `neededFiles()` of a config that imports `Tools` from its folder, which imports `Text` from there, and `Json2` from a module folder: the config, `Text` and `Tools`. `configFiles` gives the same. If `Tools.endo` changes between `readFile` and `next`, the old text runs. Calling `configFiles` and `definedNames`, or dropping the input changes no scope, no session name and no module: if `Tools.endo` is different at the next `readFile`, the new text counts.
  - **What the trust covers.** The list also has a module behind a link in the config's folder that leads to a file outside, what that file imports from its own neighbours, and a module in a linked folder. A module behind a link inside a module folder is not in it. The first entry is the config, with the text that runs.
  - `definedNames` reads nothing: if the files change after `configFiles`, it gives the names of the old texts. A module that is taken out of the list counts as missing: the statements that need it add no name.
  - `source "a.endo"` and `. "a.endo"` in a config, in a function of the config, and in a module of the list are errors at their place, with a hint that names `import`. In `init.endo` and in a module of a module folder they are none.
  - `configFiles` and `definedNames` between `next` and `finished` work and change nothing.
  - Neither a config nor a completer sees names of the prompt. A completer's names are not visible at the prompt.
  - `cd project && build 3`: if a layer with a function `build` is opened between the parts, the second part is a call. Without it, it is a command.
  - `source a.endo; f 3 |> println`: `Ready`, although `f` is not known yet. If `f` is still not known after the file ran, `next` gives the error.
- [ ] **Step 2: Run `[files]`.** Expected: FAIL.
- [ ] **Step 3: Implement.** Check the file; take out the statements with an error and enter their names as `NameKind::Lost`; a statement that finds a lost name goes out too; repeat until nothing changes. A faulty `import` or `open` counts as `openUnknown()`: a name that is then not found is lost.
- [ ] **Step 4: Run `[files]`, then the whole target.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): session files and layers`.

**Beside it:** Tasks 8, 9, 11, 12 and 15.

### Task 15: Shell properties and settings (runtime session)

Two parts, each with its own commit. **15a** starts at once: the table, the unions, the functions and the catalogue. **15b** needs C1 and version 4 of the tree, but none of the tasks above: resolver, hints and lowering. Both can be tested with session files and `resolve`, `infer` and `lower`.

**Files:** 15a: create `src/frontend/catalogue/ShellProperties.hpp`, `ShellProperties_test.cpp`; modify `src/runtime/library/Natives.endoi`, `ParserNatives.cpp` (a type with a dot in its name), `Catalogue.{hpp,cpp}`. 15b: create `src/frontend/check/LowererProperty.cpp`; modify `NameTable.cpp`, `Resolver.cpp`, `NameReporter.cpp`, `InferrerProperty.cpp`.

**Interfaces:** Produces

```cpp
enum class PropertyForm : uint8_t { Plain, Function, ReadOnly }; ///< Prompt.set, Prompt.setFunction, only Prompt.get
struct ShellProperty
{
    std::string_view name;        ///< "Prompt.layout"
    std::string_view type;        ///< "Prompt.Layout"
    PropertyForm form {};
    std::string_view before;      ///< "shell_prompt_layout"
    std::string_view description; ///< For completion and help.
};
inline constexpr auto ShellProperties = std::to_array<ShellProperty>({ … });
[[nodiscard]] constexpr ShellProperty const* findShellProperty(std::string_view name) noexcept;

// Catalogue.hpp
struct CatalogueProperty { ShellProperty const* row {}; Scheme type; }; ///< The type of the table, read.
[[nodiscard]] CatalogueProperty const* Catalogue::findProperty(std::string_view name) const;
/// Whether only session files and the prompt can use a function: those whose names start with `Shell.`.
[[nodiscard]] constexpr bool isSessionFunction(std::string_view name) noexcept;
```

The names in the table are no functions of the catalogue: `findFunction("Prompt.layout")` is null. The built-ins `Prompt.show`, `Prompt.lastExitCode`, `Prompt.set`, `Prompt.setFunction`, `Prompt.get`, `Prompt.words` and `Prompt.expand` are in `Natives.endoi` with the types of `typed-tree.md`, and `namesOf(Catalogue)` leaves out what `typedtree::isPromptBuiltin()` names, so that no program can write them.

| Before (`shell_` in front) | Name | Type | Form |
|---|---|---|---|
| `prompt_preset` | `Prompt.preset` | `Prompt.Preset` | Plain |
| `prompt_indicator` | `Prompt.indicator` | `unit -> str` | Function |
| `prompt_layout` | `Prompt.layout` | `Prompt.Layout` | Plain |
| `prompt_separator` | `Prompt.separator` | `Prompt.Separator` | Plain |
| `prompt_transient` | `Prompt.transient` | `Prompt.Transient` | Plain |
| `prompt_duration_threshold` | `Prompt.durationThreshold` | `i64` | Plain |
| `prompt_spacing` | `Prompt.spacing` | `i64` | Plain |
| `exit_confirm_timeout` | `Shell.exitConfirmTimeout` | `i64` | Plain |
| `ls_icons` | `Shell.lsIcons` | `bool` | Plain |
| `ls_directory_slash` | `Shell.lsDirectorySlash` | `bool` | Plain |
| `hyperlinks` | `Shell.hyperlinks` | `bool` | Plain |
| `integration` | `Shell.integration` | `bool` | Plain |
| `is_interactive` | `Shell.isInteractive` | `bool` | ReadOnly |
| `prompt_color_background` | `Prompt.colorBackground` | `str` | Plain |
| `prompt_color_X` for `path git_clean git_dirty git_staged indicator indicator_error exit_code duration hostname username separator badge badge_text clock` | `Prompt.colorPath`, `Prompt.colorGitClean`, … | `unit -> str` | Function |

<!-- endo-no-check -->
```endo
type Prompt.Preset = MinimalArrow | LambdaClean | OpencodeBar | Powerline | Transient | Dashboard | BoxedModule | GradientGlow | ContextAdaptive | EndoSignature
type Prompt.Layout = SingleLine | TwoLine | Boxed | Powerline
type Prompt.Separator = Hidden | Bar | Powerline | Rounded | Boxed
type Prompt.Transient = Off | Minimal | Arrow
```

The order of the cases is part of the agreement, since the engine hands over their numbers. A new case comes last.

<!-- endo-no-check -->
```endo
val Shell.bind : str -> str -> result<unit, Error> uses state
val Shell.loadEnvironment : str -> list<str> -> result<unit, Error> uses process, env, fs.read
val Shell.setUserVariable : str -> str -> result<unit, Error> uses console
```

These are what `bind KEY ACTION`, `source-env SCRIPT ARGS` and `set-user-var NAME VALUE` do at the prompt. In a session file they are written `(Shell.bind "ctrl+t" "transpose")?`.

`Hidden` was `"none"`; `None` is the case of `option`. **(call)** The cases of these types are only visible with the type in front, as in `Prompt.Layout.TwoLine`.

- [ ] **Step 1: Write the failing tests** `[prompt][properties]`:
  - The table has 28 rows, each `before` once; every type in it exists in the catalogue.
  - `Prompt.layout <- Prompt.Layout.TwoLine` calls `Prompt.set` with the text `Prompt.layout`; `Prompt.indicator <- fun () -> "> "` calls `Prompt.setFunction`; `if Shell.isInteractive then …` calls `Prompt.get`.
  - `Prompt.layout <- "two-line"` is an error with `Prompt.Layout.TwoLine`; `Prompt.separator <- "none"` with `Prompt.Separator.Hidden`; `Prompt.layout <- "two"` lists the cases.
  - `Prompt.indicator <- ">"` is an error with `fun () -> "> "`: the string form added a blank, a function does not.
  - Each of the 28 old names is an error with its new name; `shell_prompt_layout <- "two-line"` shows the whole new line. Names that start with `agent_` belong to Task 10; here they are only no unknown names.
  - `Shell.isInteractive <- true` and reading `Prompt.indicator` are errors **(call: a function property cannot be read; nobody needs it, and the tree has nothing for it)**.
  - `(Shell.bind "ctrl+t" "transpose")?` in a session file calls the function.
  - The number of each case, for all four unions, as a constant in the test: `MinimalArrow` 0, `EndoSignature` 9, `TwoLine` 1, `Hidden` 0, `Arrow` 2, and so on.
  - In a script or module, a property or a function `Shell.…` is an error that names `init.endo`. `Powerline` alone is not defined.
- [ ] **Step 2: Run `[properties]`.** Expected: FAIL.
- [ ] **Step 3: Implement.** The resolver gives `BuiltinRef { "Prompt.layout" }` as target and setter; the lowering looks into the table and calls `Prompt.set`, `Prompt.setFunction` or `Prompt.get`, with the type of the table as type argument.
- [ ] **Step 4: Run `[properties]`, then the whole target.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): properties of the shell in the catalogue` (15a) and `feat(frontend): read and set properties of the shell` (15b).

**Beside it:** everything.

## Part D: typing, errors, and proof that it holds

### Task 16: Looking at a line while it is typed

**Files:** Modify `PromptView.{hpp,cpp}`, `Prompt.{hpp,cpp}` (`look`, `examine`, `sourceOf`). Create `PromptView_test.cpp`.

**Interfaces:** Consumes `parseLine` and `checkPart`. Produces the header of Task 1, working. `examine()` gives the same `ExaminedFile` as `Checker::examine()` does for a file; what a completion offers at the place is decided in `src/ide` (R122). `analyze()` of the switch plan (Task B1) uses `PromptScope` from here.

- [ ] **Step 1: Write the failing tests** `[prompt][view]`:
  - `ls -la $HOME | (lines)`: the highlights are `Command`, `Option`, `Variable`, `Operator`, …, without gaps in words and without overlaps. After `let ls ...a = & exa ...a`, `ls` is a `Function`.
  - `let x: i64 = "a"` has one diagnostic; `let x =` has none and is `Incomplete`; `gti status` has none.
  - `look` twice gives the same, and afterwards `scope().names()` and the next session name are as before.
  - `examine`, with `|` for the place: `gi|`, `git chec|` and `Prompt.la|` give that part with its types; `echo a && l|` gives only the part `l`, with the places of the whole line; `let y: |` and `import T|` give the part although it has an error, and so does `let a = (1 + "a") ; x|` for `x`. In a comment and in an empty line there is nothing.
  - `examine` with a name of letters put at the place, as completion does: `echo $HO|`, `cat My\ Fi|` and a word in quotes stay one word. The longer first word is another name, so by D2 `xs|` is a command, `count| <- 3` an assignment to an unknown name, `open T|` the program `open`, and `x > y|` the error that shows both readings.
  - `examine` changes nothing: `scope().names()` and the next session name are as before. With `let f a = a` and `let g a = a` from earlier lines, `modules` and `imported` of `f 1|` hold only the session of `f`; with an import in the part, also that module.
  - `sourceOf` gives the line of a session that defined a function, and nothing for one that defined nothing.
  - A mistake in a line that has nothing to do with an earlier one never has a place in the earlier one.
- [ ] **Step 2: Run `[view]`.** Expected: FAIL.
- [ ] **Step 3: Implement.** The highlights come from the tokens and syntax nodes of the parsed parts, not from a second reading of the text. Behind an error the rest is highlighted by its tokens.
- [ ] **Step 4: Run `[view]`, then the whole target.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): look at a line of the prompt while it is typed`.

**Beside it:** Task 17b.

### Task 17b: Long sessions, speed, and the whole corpus

**Files:** Create `src/frontend/prompt/PromptSpeed_test.cpp`. Modify what the measurements ask for, first `NameTable.cpp` (`namesOf(Catalogue)` once instead of for each line). Create `docs/strict/prompt.md`. Modify `docs/internals/prompt.md`, `ROADMAP.md`.

**Interfaces:** Limits in Release on a quiet machine: `readLine`, `next` and `finished` of `x + 1` with 1,000 definitions in scope take 3 ms together; `look` and `examine` 5 ms each; after 10,000 lines that define nothing, memory is less than 5 MB above the start. **(call: the engine's limit is 20 ms from Enter to the result)**

- [ ] **Step 1: Run the whole corpus** through `readLine`, `[prompt][corpus]`. Expected: PASS for every line. If D1 to D9 say otherwise than the corpus, report the line instead of changing the expectation silently.
- [ ] **Step 2: Measure** the limits with a hidden test `[.prompt-speed]` in the preset `clang-release`, and record the numbers in `docs/internals/prompt.md`. `readLine` of a pasted line of 1 MB takes less than a second. Sources and interfaces of sessions that define nothing are dropped in `finished`; so are those of which everything is released and that define no type.
- [ ] **Step 3: Write `docs/strict/prompt.md`** for users: parts of a line, what a first word means, words of commands, `"…"`, what is dropped with its replacement, names across lines, session files and configs. It moves to `docs/shell/` at the switch. It says in so many words, with an example for each side, that `"\n"` in a command at the prompt stays two characters, as in other shells, while in files and in expressions it is a line break. A line at the prompt is marked with `<!-- endo-no-check -->`, since the snippet check reads files.
- [ ] **Step 4: Run the whole of `ctest --preset clang-debug`.** Expected: the same result as before this plan.
- [ ] **Step 5: Commit** `test(frontend): speed and memory of the prompt's front end`. Push and wait for CI, which runs clang-tidy.

**Beside it:** Task 16.

---

## Order

| Task | Who | Needs |
|---|---|---|
| **1** interface | language | nothing: at once |
| **17a** lines that people type | language | nothing: at once |
| **15a** table of properties, functions `Shell.…` | runtime | nothing: started |
| 2 start of a part | language | 17a for its last step |
| 3a parts of a line | language | 2, C1 |
| 4 names in layers, release | language | 1, 2, C1 |
| 15b properties in resolver and tree | runtime | 15a, C1, tree version 4 |
| 3b words and rewritten calls | language | 3a |
| 8 here-documents, then 9 backslashes and `>&2` | runtime | 3b |
| 5 tree of a part | language | 3b, 4, tree version 4, lowering of commands (C2) |
| 6 **milestone** | language | 5 |
| 7 variables | language | 5 |
| 10 commands of the shell | language | 6, 7 |
| 13 types and modules | language | 6 |
| 11 aliases | language | 10 |
| 12 dropped syntax, foreign commands | language | 9, 10 |
| 14 session files | language | 10, 13 |
| 16 view | language | 12, 14 |
| 17b speed, whole corpus | language | 8, 9, 12, 14, 15b |

At the start, Tasks 1, 2 with 17a, and 15a run at the same time. Then 3a and 4; then 6 and 7; then 10 and 13; then 12 and 14, with 11 beside them. Two implementers of the language session are enough. Tasks 7, 8 and 9 all add to `ParserCommand.cpp`, and 7 and 9 to the table of `ExpansionRule`; whoever merges second resolves it and adds the test that needs both.

**What the runtime session can use when:** the headers after Task 1; the shared words after Task 3b; trees of typed lines after Task 6; everything that its Tasks 4 and 5 need after Task 10; its Task 6 after Task 14; its Task 8 after Tasks 14 and 15b; B4 of the switch plan after Task 16. B1 uses `PromptScope` from Task 4.

## Not in this plan

- Effects and `uses` in session files: plan 1.2. Contracts: plan 1.3.
- The names and descriptions that completion offers: B2 and B4 of the switch plan. This plan gives the part around the cursor with its types and the names in scope; `src/ide` decides what fits there.
- Recognised output such as `docker ps |> …`: a plan of its own, if at all.
- `<(…)`, aliases in pipelines, `umask` and `ulimit` for the shell itself.

## Decided

On 2026-12-23, by the language session with the runtime session on the owner's general instruction; the owner may correct them.

1. In a command at the prompt, `"…"` follows the shell, so `"\n"` stays two characters. In files and in expressions strings stay as they are.
2. `sort`, `head`, `find` or `sum` at the start of a line is always the command. If the argument is a list in scope, the hint shows `(sort xs)`.
3. `$(…)` as a whole word is divided at blanks. `(& cmd)?` gives one argument.
4. In `init.endo` and directory configs, every statement that checks is run. Faulty ones and those that use names from them are left out, each with a message. One typo must not cost the `PATH` that a later line sets.
5. `>&2` is `outputToErrors` in version 4 of the tree.
