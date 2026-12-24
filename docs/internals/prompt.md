# The front end of the prompt

## Purpose

A line typed at the prompt, `init.endo`, a directory config, a completer and `endo -c` become typed trees of
kind `session`, which an engine runs. This document says how such a text is read, and how the shell and the
front end work together. The trees are described in [The typed tree](typed-tree.md).

The front end runs nothing, does not know the engine and reads no variables of the environment. It reads
modules through the file system that it is given.

It is not finished. The headers exist; behind them, every input that is not empty is still the error
`not supported yet`.

## Interface between the front end and the shell

The headers are in `src/frontend/prompt`. They say what each function does and returns.

| Header | Content |
|---|---|
| `Prompt.hpp` | `PromptFrontEnd`, which knows the names in scope, and `PromptInput`, one line or file that is being run |
| `PromptTypes.hpp` | what they give out: `PromptPart`, `ReleasedDefinition`, `NeededFile`, `DefinedName` and others |
| `PromptScope.hpp` | the names in scope |
| `PromptView.hpp` | a line while it is typed: colors and mistakes |

The shell runs an input in a loop:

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

A line comes without its last line break; several lines have breaks only between them.

The front end hands out one tree after the other, since a part can depend on what the part before it did.
`finished()` tells it which definitions count, and it answers with those that nothing can reach any more.
It has to be called after each part, before the next call that changes something. The const functions
`sourceOf()`, `scope()`, `look()` and `examine()` can be called in between, so the shell can show where a part
failed, also if that part defined nothing. An empty list of definitions says that the tree ran and nothing counts; its
modules stay. No list says that the tree could not run at all; its modules are given out again.

The loop needs this from the engine:

| What | Why |
|---|---|
| `Outcome::counted`, a `std::optional<std::vector<typedtree::BindingId>>` | D7; `Session::definitions()` has the numbers |
| `Outcome::place`, an optional `{ session, file, range }` for a failed check | A check can fail in a function of an earlier line; the file name of all typed lines is `""` |
| `Engine::setLastExitCode(int)` | A part can fail in the checker |
| `Engine::release(std::span<ReleasedDefinition const>)` | D6; memory of long sessions |

Besides the signatures, this is agreed:

- The generator hands `Prompt.set` and `Prompt.get` the concrete type. For a union it is the number of the case from 0, in the order of `Natives.endoi`. A test of each side pins this order; a new case comes last.
- **Trust in a config.** The shell calls `resolveConfig(path)`, once for each decision and once each time it enters the folder. The `PromptConfig` that this gives has read the config and all its modules, and reads nothing again: `files()` is what the decision covers, `definedNames()` are the names to show, and `read(layer)` is what runs. So `dirconfig allow` shows the names, marks those that are commands (it knows PATH and its own commands), and stores the SHA-256 over `files()`. The hash covers all members of each `NeededFile`: the paths, the text and the imports, which say what file each import line leads to. (two links that swap their targets leave the files the same, but not the names) If the hash differs later, the shell asks again. The list holds every module that is found next to the config or next to such a module, also if the config lies below a module folder; if the config is a link, this means next to the real file or next to the link. Left out are only the modules that an import finds through a module folder, and their neighbours. But whatever lies at or below the folder of the config belongs to it, however it was found (R154); for a config somewhere in a folder that was put into a module folder, that is the whole folder. `source` and `.` are errors in a config and in the modules of that list, since the hash does not cover what they run; the runtime refuses them as well, because a function of the user's own modules can call them.
- **Effects.** `PromptPart::effects` says what a part does with all that it calls, once `PromptFrontEnd` gets `EffectChecks::On`; without that, which is still the default, it is empty and the part may do anything. What is not known counts as `process, state`, never as nothing. A function of an `init.endo` that does more than its `uses` says counts with what it really does. How the prompt shows a value is not an effect of the line: `ls` alone has `fs.read`, and `console` only if the line itself prints.
- The shell gives `endo -c` its `args` and its exit code: `42` shows 42; `false` ends with 1, `exit 3` with 3, `false; true` with 0, a mistake with 1.

## Decisions

The numbers are used in the code and in messages about it. Reasons stand in parentheses.

### D1. A line is a list of parts

- A line is divided into *parts* by `;`, a line break, `&&`, `||` and `&`. Each part becomes one tree. Only the top level of a line is divided.
- `&&` and `||` have the same rank and go from left to right, as in shells. A part that is skipped leaves the state for the next `&&` or `||` as it was.
- A line break divides like `;`: the next part runs also after a failure, as in a shell. A line that begins with `|`, `|>`, `&&` or `||` continues the part above it. A line that begins further right continues only a construct of row 4 or 5 in D2, such as `let f x =` or `if x then`, and so do `else`, `elif` and `with`. An indented line below a command or a value is a part of its own: `echo one` and an indented `echo two` are two commands, as in a shell.
- `cmd & cmd2` starts the first in the background and goes on (as in every shell). `a && b &` is an error.
- Behind a value or a call, `&` is an error: `log "x" & make` would otherwise give the output of `make` to `log`, in the foreground. The same holds in the value of a definition; in parentheses, `& make` is an argument as in files.
- A `&` that touches an unquoted word with `://`, as in `curl http://x/?a=1&b=2`, is an error that shows the address in quotes. (it would shorten the address and run the rest)
- **`&&` between truth values.** If the text behind `&&` or `||` starts a command by D2, or the part in front is a command, it divides the line. `ls` and `ps` of row 12a in D2 count as commands there. Otherwise it is the operator on truth values. So `x > 3 && echo big` works, and `a && b` with two truth values is one value. A function of the user that is called without `()`, or one with `...rest`, counts as a command there, so `x > 3 && check` calls `check`. But it does not divide the value of a `let` or of `<-`: `let ok = x > 3 && check` is one value, and so a type error that shows `check ()`, since `ok` would be only `x > 3` otherwise. (both habits work, and the text decides, not the types)
- **A `result` or `unit` in front of `&&`.** Here the types decide: in `a && b`, `a || b` and longer chains, a first operand of type `result` or `unit` ends like a command, so it is a part of its own, and so is each operand behind it: `f () && println "done"` and `g () || println "failed"` work, from left to right. (as an operator, it could only be an error) If the first operand is a `bool`, it stays one value, so `ok && f ()` is an error with the hint `if ok then (f ())?`. In parentheses, in the value of a `let` and in a condition nothing is divided. `"a" |> println && println "b"` is an error, since `&&` comes before `|>`; it shows `("a" |> println) && println "b"`, which is divided.
- What a part in front of `&&` or `||` must be: a command, a statement, or an expression of type `unit`, `bool` or `result`. A `bool` decides and is not shown; `false` counts as failed with code 1. Any other type is an error: `a value of type X cannot decide whether the next command runs`. For `x > 3 && println "big"`, where the operator gets a `unit`, the hint is `if x > 3 then println "big"`. (a value whose truth would have to be guessed is a trap)
- With `endo -c` everything is the same: `endo -c '42'` shows 42, as today. `args` has the arguments behind the text. The exit code is that of the last part that ran, or of `exit`.
- The words `true` and `false` alone as a part are the commands of every shell: they show nothing and end with 0 and 1.
- The whole line is checked before its first part runs. A mistake anywhere means that nothing runs. (half a line that ran is worse than none) Behind a part that can change the names (`cd`, `source`, `.`, `dirconfig`), this first check looks at syntax only. The same holds behind a call of a function that has such a command, or calls one that does.
- Right before a part runs, it is read again if the names have changed since. So `cd project && build` finds a `build` from the config of `project`. An error that appears only then ends the line: nothing behind it runs, also not behind `||`, and `$?` is 1. This also holds for the error of D7. What is skipped is not reported, since its names could come from the folder.
- Ctrl-C, `exit` and an abandoned program end the line. A failed check counts as a failure with code 1.

### D2. What a part starts with

The first row that fits counts. "Name" is the longest start of the first word that is a name, with dots.

| # | The part starts with | It is |
|---|---|---|
| 1 | nothing, or a comment with `#` | nothing |
| 2 | something from the first table in D5 | an error with the replacement |
| 3 | `&` | a command, as in files |
| 4 | `let`, `if`, `match`, `for`, `while`, `try`, `fun`, `lazy`, `assert`, `assume`, `break`, `continue`, `yield`, `unreachable`, `private` | that construct |
| 5 | `type X` followed by `=`, `<` or `'`; `seq {`; `module X =`; `import`, which is an error unless capitalized names follow; `open X` if a module `X` is in scope | that construct. Otherwise it is a program: `seq 1 5`, `open Documents`, `module load gcc` (`open` is a program on macOS) |
| 6 | `export`, `exit`, or `NAME=` directly followed by the value | see D4 |
| 7 | `true` or `false` alone | see D1 |
| 8 | a whole number literal, also with a unit; `(`, `[`, `{`, `-` and a digit | a value. So is a word such as `1+2` or `3*x`: numbers and values in scope, with operators between them, if it stands alone or an expression goes on behind it. With anything else behind it, as in `gcc-13 a.c` with a value `gcc`, it is an error that shows `& gcc-13 a.c` and `gcc - 13`. With a `/` in the word, only numbers make a value. `7z x a.zip`, `2to3 f` and `192.168.0.1` are commands |
| 9 | a string | an error if it stands alone and has a `/` or is only one variable, as `"/opt/my app/run"` or `"$SHELL"`: it shows `& "…"` for the program and `println "…"` for the text. The same if `*`, `..` or `-` alone or `> out.txt` follows. Otherwise a value if it stands alone or if `.`, `?`, `;`, `&&`, `\|\|`, `\|>` or an operator with blanks on both sides follows. Otherwise the path of a program: `"/opt/my app/run" --all`. So is a string with a `/`, or of one variable, in front of a redirect: `"/opt/my app/run" > a.log`. A word with `$` is a value only if `\|>`, `==`, `!=` or `?\|` follows: `$HOME \|> println`; `$EDITOR a.txt` is a command |
| 10 | a word with `/`, or one that starts with `~` or `.` | a program. If it is `a/b` with values of the user, or one and a number, as `x/2` and `2/x`: an error that shows `a / b` and `./a/b` |
| 11 | a name of the user that is in scope | see below |
| 12 | `ls` or `ps`, if a `\|>` follows in the part before any `\|` | the list of the function: `ls \|> …` is `(ls ".")? \|> …`, `ls src \|> …` is `(ls "src")? \|> …`, `ps \|> …` is `ps () \|> …`. An option such as `-a` is an error there, and so are several operands, a pattern and a redirect, as in `ls a b \|> f`: it shows `(& ls a b)? \|> …` (as today) |
| 12a | `ls` alone or with one folder, or `ps` alone, without a redirect, `\|` or `&` behind it | the value of the function: `ls` is `ls "."`, `ls src` is `ls "src"`, `ps` is `ps ()`. It is shown as a table, with hidden files, and an `Error` is a failed part. In front of `&&` and `\|\|` it counts as a command: it is shown, and its failure decides. An operand that is quoted or a value is a name and not a pattern: `ls "photos [2024]"` is `ls (Command.quote "photos [2024]")`. The same in row 12 |
| 12b | `ls` with a word that begins with `-`, or `ps` with any argument | the program of the system, also in front of `\|`: `ls -la`, `ps aux`. Where there is none, as on Windows, a message says so, and that `ls` without options is built in |
| 12c | any other `ls` or `ps`: with `\|`, a redirect, `&`, several operands, a pattern, also behind quotes as in `"my dir"/*.txt`, `...list`, or `$NAME` or `$(…)` as a whole word, which can be none or several | the built-in command, one name for each line |
| 13 | `env` or `exec` followed by a string | the function, as in `env "HOME"`; but `env "A=1" make` is the program, and with a `/` or only one variable in the string, as `env "/bin/zsh"`, it is an error that shows both. `exec` is the function only if a list follows the string; otherwise it is the error of row 16 that names `cmd; exit` (today's documents use it everywhere) |
| 14 | a built-in command, or one of `env fold join last split sum time zip` | the command. The library functions of these names are written in parentheses or behind `\|>`: `(sort xs)`, `xs \|> sort` (`sort file`, `time make` and `zip -r a.zip d` are habits; which programs are installed must not matter, except for an option that the built-in command does not know: see below the table). If there is a function of this name, and any argument is a list such as `[1; 2]`, the name of a list of the user, or a function or such a list in parentheses, an error shows both, as `(sort xs)` and `& sort xs`: `join "," xs`, `head 3 xs`, `find (_ > 1) xs`. `sort [ab].txt` has a pattern |
| 15 | another name of the library that is not in the second table of D5, or a capitalized name in front of a dot whose module or type is in scope | a value or call: `println "a"`, `Json.query …`. If `>` or `>>` and what looks like a file follow, as in `println "a" > log.txt`, it is an error that shows `File.writeAll "log.txt" (…)` and `& println "a" > log.txt`. The same for a function of the user. A name without `.` or `/`, as in `> log`, stays an unknown name |
| 16 | a name from the second table in D5 | an error with the replacement |
| 17 | anything else | a command |

**The program of the system takes over** from some built-in commands (rows 12c and 14) if they do not know an
option or its value, as in `& ls -l`, `head -20 f` or `sort -h`; from `ps` with any argument, and from `find` with an action
that it does not have, as `-exec` or `-delete`. It gets the same words, as if its
name stood in quotes, and this holds in files too. The column `systemProgram` in `src/commands/Table.cpp` says for
which commands: only for some that read. A command that changes files or ends processes never changes. If there is
no such program, as on Windows, the built-in command reports the option.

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
- `x = 3` is an error that names `let x = 3` and `x <- 3`. `x=3` alone names `let x = 3` and `export x=3`. (in a shell it sets a variable of the shell, which Endo has not)
- A bare word is read like this only at the start of a part. In the body of a function, a branch or a loop, a command needs its `&`, also at the prompt. The message says so. (names of parameters would make the meaning of a word hard to see)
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
| `$(command)` | its output. In it stands a pipeline without `&`; `&&`, `\|\|` and `;` in it are errors, and so are the commands that act on the shell itself, such as `cd`, `unset` and `export` (in other shells they change only a copy of the shell): `$(realpath DIR)`, `$(sh -c '…')` |
| the same as a part of a word or in `"…"` | the text at this place, never divided |
| `$NAME` as a whole word | one argument, or none if it is empty. It is not divided at blanks (as in zsh, fish and today; a program that gets `-a -b` as one argument complains). Where exactly one word is needed, see below |
| `$(command)` as a whole word | one argument for each word of the output, as in bash and zsh |
| `>&2`, `1>&2` | the output goes to where the errors go: `outputToErrors` |
| `\` in front of a character that is no letter and no digit | that character without its meaning, as in quotes: `My\ Files`, `\;`, `\*`. In `[…]` and `{…}` it is an error |
| `\` in front of a letter or digit | an error, as in files, except in a path from a drive such as `C:\Users`, where `\` always separates folders, so one in front of a blank and another word is an error: the path needs quotes. `\\server\share` needs single quotes |
| `\` at the end of a line | the command goes on in the next line, also behind `&&`, `\|\|` and `;`. Without a next line the input is incomplete |
| `"…"` | as in a shell: `\` counts only in front of `$`, `` ` ``, `"`, `\` and a line end. Everywhere else it stays, so `"\n"` and `"\."` are two characters each |
| `#` in front of a word | a comment. `//` and `(*` start none in a command: `echo a //b` has two arguments |
| `'…'` | literal |
| `$"…{x}…"`, `(expr)`, `...list`, `*`, `?`, `[a-z]`, `{a,b}`, `~` | as in files. A pattern that matches nothing is an error |

- In expressions of a typed line, `$NAME`, `${NAME}`, `$?` and `$(…)` are values of type `str` (`$?`: `i64`), also in `"…"`. Apart from that, strings in expressions are those of files, with their escapes.
- `$name`, if `name` is a value of the user that was not made with `let export`, is an error that shows `(name)` and `(env "name" ?| "")`. (which of them was meant is not certain) The same holds for a function, a parameter and any other name that the part itself defines.
- `$RANDOM`, `$UID`, `$LINES`, `$_` and others that a shell has without exporting them are errors that name a replacement. Here they would be empty. Whether the environment has one is not known when a line is read, so the message also shows `(env "UID" ?| "")`.
- A word that begins with `$NAME`, `${NAME}` or `$(command)` directly in front of a `/`, also in `"…"`, is never a path from the root: if the text in front of the `/` is empty when the line runs, the command does not start, and the part fails with a message. So `rm -rf $DIR/x` never means `rm -rf /x` (bash runs that). The tree has `(Command.notEmpty "message" text)?` for it. Whoever means it writes `$"{env "DIR" ?| ""}/x"`.
- `$(f)` with a function `f` of the user is an error that shows `(f ())` and `$(& f)`. A `&` is allowed there and says that the program is meant.
- A `$` in front of anything else is a character, as in `a$`. A letter outside of ASCII directly behind `$NAME` is an error that shows `${NAME}`, since shells do not agree on where the name ends.
- **Function with `...rest`:** its arguments are words as above. Each gives one element, a pattern one for each file. Redirects, `&` and `|` behind it are errors that name the program in it. (such a function is no stage; an alias in a pipeline does not work today either)
- **`cmd |> f`** is `(& cmd)? |> f`. With a command that acts on the shell itself, such as `cd` or `source`, it is an error.
- **`cmd | f`** runs the program `f`. If `f` is a function of the user, or the definition of `f` had a mistake, a warning says so. For a function of the library there is none, since `sort` and `head` are programs, too; only if there is no such program, the message shows `| (f)`.
- **To a built-in command, the words of `$NAME`, `$(command)` and of a pattern are data**, never options: `rm $(ls)` removes files. Only a written `...list` passes options along, as in `ls ...(split " " $(echo -l))`.
- **Where exactly one word is needed** (`cd`, `source`, the folder in `ls $DIR |> f`, a parameter in front of `...rest`), `$NAME` as a whole word is that word, also with blanks in it. If it is empty or not set, the command does not start, and the error names the variable. (`cd $HOME` is a habit, and in other shells an empty variable goes to the home folder without a word) `$(…)` there is an error that shows it in quotes: `cd "$(pwd)"`.
- **Here-documents.** The text starts in the next line, whatever is open there, and ends at the first line that is the word. Behind `<<` and its word, the line can only hold more of the command line: words, strings and `$(…)` that close there, redirects, `|`, `&&`, `||`, `;`, `&` and further `<<`; no comment, no `\` at the end, no definition or expression, and no `&&`, `||` or `|` whose command would stand below the text. Inside of brackets or `$(…)`, the word is the last thing on its line, as in `"$(cat <<'EOF'`. A faulty statement of `init.endo` with a `<<` in it ends the file there. At the prompt, `<<` or `<<-` right in front of a word or quote starts one wherever it stands outside of strings and comments; to compose functions, write a blank behind `<<`. Where no here-document can stand, its lines are text all the same and the part is refused. `<<EOF` takes the lines up to one that is only `EOF`; `$NAME`, `${NAME}`, `$?`, `$(…)` work in it, and `\` in front of `$`, `` ` `` and `\`. With `<<'EOF'` or `<<"EOF"` nothing does. `<<-EOF` removes tabs at the start of lines. Without quotes, a `\` at the end of a line joins it with the next one, which then is not `EOF`. `<<< word` gives the word and a line break; `<<< (expr)` works too. A `$(…)` in it that fails stops the command, as one in an argument does. The word behind `<<` cannot be a number, quotes are around all of it or none of it, and `0<<` is an error. All of them are for the first stage only, and only one per command. The input is computed before the arguments, as for `xs |> cmd`; it shows only if two `$(…)` of one command have effects on each other. (the tree has one `input`)

### D4. Commands that the front end rewrites

| Written | Becomes |
|---|---|
| `A=1 B=2 cmd` | the variables of the command. In front of a built-in command it is an error, as in files; the hint quotes the name: `LC_ALL=C "sort" f` |
| `export X=y Z=w` | `Env.set` for each, after all values are computed: if one fails, none is set. The value is one word: not divided, no patterns, `~` at its start and behind `:` |
| `export X`, `export` | errors that name `export X=value` and `env` |
| `exit`, `exit 3`, `exit $?` | the built-in `exit`; without a number with `$?` (as in shells) |
| `agent_x <- …` | a warning: the AI features are not available yet, and the line has no effect. It is no mistake of the file |
| `unset`, `jobs`, `fg`, `bg`, `wait`, `bind`, `history`, `dirconfig`, `source`, `.`, `source-env`, `set-user-var` | `builtinCommand`. All but `jobs` and `history` are the only stage of their command |
| `source f`, `. f` | the shell runs the file after this part. If the name does not end with `.endo`, it is an error that names `source-env` for files of other shells: in the check if the name is written out, else when it runs, before anything is read |
| `cmd &` | `command` with `background`; an error with a function stage |

**`& { A = "1" } x && y`** sets `A` for `x` only. Today it holds for the whole line. (`A=1 x && y` in a shell)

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
| `!ok`, also `& !ok` | `not ok` |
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

`let x=1` of bash is a `let` of Endo and means the same. These stay ordinary programs or commands of Endo: `printf`, `test`, `time`, `kill`, `echo`, `pwd`, `read`, `bind`, `history`, `log`, `r`. (`log` and `r` are built-in only in zsh, and `log` is a program of macOS)

Messages in files that promise something of the first table "at the prompt" lose the promise.

### D6. Names across lines

- Each definition belongs to a *layer*: the prompt with `init.endo` and sourced files, or one directory config.
- A name means its newest definition whose layer is there and which counts. A type and a value can have the same name; among values, cases and types that can be called, and between a module and an older value, the newest counts. If a layer goes, what it hid is visible again. A definition typed while a config is active belongs to the prompt and stays.
- `import` and `open` count like definitions, at the time when they ran. A module is read once for the life of the shell, counted from the first part that is given out with it. So one with a mistake is read again at the next import. If its file is different later, a notice says once that the shell keeps the version it has read. If the tree with it could not run, the module is read again at the next import; if its text or one that it needs is different then, it gets a new name such as `./Text`, since the engine can know the old one.
- What an `import` or `open` that was skipped or failed should have brought is an error for the rest of the line. If the names behind an `open` are not known, the rest of the line does not run.
- A typed `import Text` looks in the user's module folders first, then in the working directory. A module from the working directory is announced with its path the first time. In a session file, the folder of the file comes first, as in every file.
- A new definition does not change older functions. A type that is defined again is a new type. If a message has both, the older one is called `Point (defined earlier)`.
- `private` at the typed prompt is an error. In `init.endo`, a config and a sourced file it keeps the name from the prompt.
- Everything named at the top level outlives its part, also what is private, since kept functions may use it. Private bindings are not exported.
- `let use` at the top level outlives its part. It is closed when the shell ends, or when its layer goes. Defining the name again does not close it. (a function may still use it)
- A mutable value can be assigned to from later lines, and every function sees the new value.
- **What is released.** A definition is given to the engine for release, once, if all of this holds: it counted; no name in any layer means it any more, also after closing layers; no function, lambda, `lazy`, `seq` or closing function of another session tree uses it, and no `main` uses it as a function value or in a partial application; none of these in its own tree does either (a function that calls itself and its own `initTopLevel` do not count); it is no `let use`. Types are never released. After that no tree imports the name. A value that a later line only showed can go, since that `main` has run. A function that is released does not hold on to anything any more: after `let s = …` and `let f () = s`, both typed again, the older `s` goes with the older `f`. What a lambda in it uses stays, since a value that it gave can have the lambda.
- Session files see neither the prompt nor each other. What a completer defines never reaches the prompt.

### D7. What counts after a run

- The engine gives the numbers of the bindings that count. Types count always, `import` and `open` if the tree ran.
- After a failure, the prompt, `init.endo` and sourced files keep what counts. A directory config keeps nothing.
- If a later part uses a binding that a part before it should have defined but did not, the later part fails: `'x' has no value, since the command that defines it did not run`. It never falls back to an older `x`. Nor does `$x` behind a `let export x` that did not run, although the environment still has the older value. `env "x"` reads the environment itself, so it gives that older value, and so does a program that is started. Later lines see the older definition again.
- **No definition is replaced by a program.** If a line has a mistake, or a definition in it fails, and nothing else defines the name, then a later use of the name is an error: `'clean' is not defined, since its definition had a mistake`. So `clean build` never runs a program `clean` then; `& clean build` does. A built-in command such as `ls` does not count as another definition, but a function of the library such as `println` does. Words that would not be a value or call of the name, such as `clean-all`, stay programs. A definition that was skipped, as in `which bat && let cat ...args = & bat ...args`, changes nothing.
- **Mistakes in session files.** In `init.endo`, every statement that checks is run. A faulty one is left out, and so is each one that uses a name from it, with a message for each. An older definition of such a name does not step in, nor does what an earlier `open` brings if a later `open` does not run. A typed line, a directory config, a sourced file or a completer with a mistake does not run at all (whoever typed `source` is there to correct it).
- **Parts of a session file.** `init.endo` and a sourced file end a part behind each top-level statement that has a
  `source` in it, also inside of an `if` or `for`; a file without one is one part. A part is checked when the parts in
  front of it and the files that they sourced have run, and it sees the names of both, private ones of its own file
  included, but not those of the prompt. What a mistake leaves out stays out for all later parts, and so do the lines
  that it leaves open. The mistakes in the syntax are known before anything runs; a sourced file with one of those does
  not run at all. Another mistake in a later part is shown when its turn comes: `init.endo` leaves the statement out, a
  sourced file stops. The one sentence about what did not run comes at the end of such a file. A part that fails ends the
  file, and so does a sourced file that fails while it runs. A sourced file with a mistake counts in `init.endo` like a
  faulty statement at that place: the names that it did not define are missing below, and the rest runs. A sourced file
  that runs a faulty one stops there, as it only runs as a whole; for its `init.endo` it is the faulty one then. All places are those in the whole file.
- **Text that a faulty statement leaves open.** If a here-document, a string or a block of another shell such as
  `if …; then` is open at the end of a faulty statement, the statements up to its end do not run either, since they
  can be its lines. So are the lines below a `try` or `function foo`, also between the braces of `foo () { … }` and
  behind an empty line. Without an end, that is the rest of the file. Behind an open bracket, or behind `&&` or `|` at
  the end of a line, commands and values do not run up to the next definition or empty line. A `{` at the end of a line
  holds them back behind an empty line, too. Each line is named once as left out, or runs, unless it is empty or a
  comment; a line that the parser skips belongs to the statement above it. A first message says how many statements of
  `init.endo` did not run, and where.
  A here-document or a string over several lines in a faulty statement is hidden from the parser, so nothing in it
  opens anything. A `do` or `then` at the start of a line or behind a `;` opens a body, whatever follows it, and a
  `{` below `foo ()` does, too. Only a `}` where a command can start ends the body of a function.
- **What a config brings.** `definedNames()` also gives the names that the config imports and opens, since these can
  hide a command, too; and the variables that `let export` sets. A
  config with a mistake has no names, but an error that says why it does not run.

### D8. Strict and lenient

| Rule | At the prompt |
|---|---|
| unused value or result | lenient for the part itself: it is shown or decides. Strict in blocks |
| effects, loops and recursion that may not end (checked with `EffectChecks::On`) | inferred, never asked for: a line needs no `uses` and no proof that it ends. A `uses` that is written has to be right, and a function goes only where its effects are allowed. `init.endo` and sourced files run with a warning if they declare too little; a function where its effects are not allowed is a mistake there, too. Directory configs, completers and modules have to declare what they do, as any other file |
| types of functions | inferred |
| exhaustive matches, types, number sizes | strict, as in files |
| capture of a `let mut` local, places of `yield`, `break`, commands | strict |
| a type that is not known at the end of the part, as in `let mut xs = []` | an error that asks for a type. In a file, a later line could tell it |
| contracts | `not supported yet`, as in files |

**What a bare value does,** by its type:

| Type | Effect |
|---|---|
| `unit` | nothing is shown |
| `result<T, E>` | `Error` ends the part as a failure, with its code and message. `Ok ()` shows nothing, another `Ok` is shown |
| a command as the part | as `(& cmd)?`: it prints, and the value of a function stage is shown, as in `ls \| (lines)`. A text is printed as it is. If the command fails, its code counts and nothing is shown. In front of `&&` and `\|\|` the command decides, or the value if it is a `bool`. Not inside of a block |
| a function | an error that shows its type: `'f' needs an argument: i64 -> str` (`<function>` helps nobody) |
| any other | `Prompt.show`; of `None` and `[]`, the missing part of the type does not matter |

### D9. When a line is incomplete

- `Incomplete`: the first error is that the text ends where more is needed. That is an open bracket, string, comment or here-document, or an end behind `|`, `|>`, `&&`, `||`, `\`, `=`, `->`, `then`, `else`, `do`, `with` or another operator.
- Then Enter adds a line and no error is shown. On an empty last line, Enter submits, so that nobody is stuck; the error is shown then.
- `Open`: the text is complete, but its last line is an indented block of a construct, or starts with `|`, `elif`, `with` or `and`, or it is a `let rec` that uses unknown names and has no other mistake. So an `else` or another arm can follow. Enter adds a line; on an empty last line, Enter submits.
- Whoever reads lines one by one, as `endo --lines` does from a pipe, uses `PromptFeed`. An open text waits for the next line, and `goesOnWith()` says whether that belongs to it. An empty line inside of a block does not end it there. If a block has a mistake, none of its lines runs on its own.
- The same holds for every line that is refused: what belongs to it is dropped with it. That is the next line behind a `\` or an operator such as `&&`; everything up to the end of a here-document, a string or a bracket, or of a `(*` at the start of a line; indented lines; lines that start with `|`, `&&` or a word such as `else`; and what stands between `; do` and `done`, `; then` and `fi`, `case` and `esac`. (text that was typed as data must not run) Behind the mistake only the text can tell this (`isOpenAtEnd()` in `PromptRest.hpp`), and in doubt a line is dropped.
- An empty line ends a bracket, a comment, a loop and a branch in a refused line, but not a here-document or a string. (one bracket too many must not take all that follows) If `do`, `then`, `in` of a `case`, or `{` is the last word of its line, a body follows, and only `done`, `fi`, `esac` or `}` ends it. Behind `&&`, `|`, `|>` or `finally` at the end of a line of a refused text, all lines are dropped up to an empty one, unless the next is indented: nobody knows how many belong to it. If only an operand is missing, as in `let x = 1 +`, an empty line ends the text, and a line behind it that is not indented and does not make it right is on its own.
- Nothing is dropped in silence. When the dropping ends, `PromptFeed::next()` gives a `FeedNotice` instead of a text, which says which lines did not run and what has no end: `lines 2 to 41 belong to the refused line 1 and did not run: the quote ' in line 1 is not closed`. The lines are those of the whole input.
- `and`, `do`, `done`, `elif`, `else`, `fi`, `finally`, `then` and `with` at the start of a part are never programs, but an error that says what they belong to. `& done` still runs a program of that name.
- Limits of lines that come one by one: `if a then b` on one line runs at once, so an `else` below it is an error, and its body does not run. A `let rec` on one line waits for an `and` below it only if all that is wrong with it is an unknown name. An open block runs when the next line that is not empty has been read, or at the end, so a command in the block cannot read that line. `fi`, `done` and the like behind a faulty line are dropped without a message of their own.
- The history, which belongs to the shell, does not keep a line that begins with a blank.
- A complete text runs at once, also a function on several lines. Shift+Enter adds a line, as today.
