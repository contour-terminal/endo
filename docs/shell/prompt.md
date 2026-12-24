---
title: The Prompt
description: How a line that you type is read, and how that differs from bash.
---

# The Prompt

At the prompt you type commands as in other shells, and the same language as in files. This page says
how a line is read. What a file needs and the prompt does not: `&` in front of a command, a `uses`
line, and types that you write out.

## Command or language

The start of a line decides.

| The line starts with | It is |
|---|---|
| `let`, `if`, `match`, `for`, `while`, `try`, `fun`, `type`, `module`, `import`, `open` and the like | that construct |
| a number, `(`, `[`, `{`, or a string | a value |
| a name that you have defined | a call or an expression |
| `println`, `Json.query` and other names of the library | a call |
| `&` | a command |
| anything else, also `ls`, `sort`, `time` | a command |

```endo-prompt
ls -la                       # a command
let n = 6 * 7                # the language
n * 2                        # your value: shows 84
echo (n * 2)                 # a value as an argument of a command
```

- A name that you have defined wins over a program of the same name. After `let test = 5`, the line
  `test -f x` is an error that shows `& test -f x`.
- `sort`, `head`, `find`, `sum` and the like are the command at the start of a line. For the function
  of that name, write `(sort xs)` or `xs |> sort`.
- Inside a function, an `if` or a loop, a command needs `&`, also at the prompt.
- `type`, `open` or `seq` followed by something else is a program, as in `seq 1 5`.
- `import` at the start of a command always reads a module. `import shot.png` is an error; to run the
  program of that name, write `& import shot.png`.

## Names from line to line

What you define stays until the shell ends. A new definition with the same name does not change older
functions:

```endo-prompt
let n = 1
let f () = n
let n = 2
f ()                         # 1
```

If a line that defines a name has a mistake, or fails, the name is not defined. Endo does not run a
program of that name instead: `clean build` is then an error, and `& clean build` runs the program.

`import Name` reads the module `Name.endo` from your module folders, then from the current folder, and
tells you the path when it takes it from the current folder.

A time that the prompt shows on a terminal, as in the table of `ls`, is in your local time. The same value
in `println`, in `$"{…}"`, in `formatDateTime`, and in what goes to a file or a program, is in UTC:
`ls` may show `14:00` where `println f.mtime` writes `12:00`.

## Words of a command

| You write | The command gets |
|---|---|
| `$HOME`, `${HOME}` | the variable as one argument, also with blanks in it; none if it is empty |
| `$(cmd)` | one argument for each word of the output |
| `"$(cmd)"`, `"a $HOME"` | one text |
| `'$HOME'` | the text as written |
| `"…"` | as in a shell: `\` counts only in front of `$`, `` ` ``, `"`, `\` and a line end |
| `My\ Files`, `\;`, `\*` | the character without its meaning |
| `*.txt`, `[a-z]`, `{a,b}`, `~` | the files or words. A pattern that matches nothing is an error |
| `(n + 1)` | a value of the language |

```endo-prompt
printf "<%s>\n" $(echo a b)  # <a> and <b>
echo "[$NOPE]"               # [] if NOPE is not set
let d = 2
echo (d)                     # not $d: that is a variable of the environment
```

A word that starts with `$NAME` or `$(…)` directly in front of a `/` is never a path from the root:
if the part in front of the `/` is empty, the command does not run.

## `;`, `&&` and `||`

`;` and a new line run the next command also after a failure. `&&` runs it after success, `||` after
failure. `&&` and `||` have the same rank and go from left to right.

```endo-prompt
false || echo yes            # yes
false && echo no; echo next  # next
let x = 5
x > 3 && echo big            # a truth value decides like a command
```

- What stands in front of `&&` or `||` has to be a command, a statement, or a `bool` or `result`.
  A number there is an error.
- A command in `$(…)` that fails stops the command around it, which counts as failed with that exit
  code. `||` can handle it, and a command behind `;` still runs.
- `$?` is the exit code of the last command.

## Pipes and functions

`|` connects programs. A function in parentheses can be a stage of a pipe; `(lines)` turns text into
a list of lines.

```endo-prompt
ls | (lines)                 # ["notes.txt"; …]
```

The stage behind a function reads what that function gives. `ls | (lines) | (length)` is an error,
since `length` reads a list and a pipe carries text. Take the value out of the command and go on with
`|>`:

```endo-prompt
(& ls | (lines))? |> length  # the number of lines
ls |> map (_.name)           # ls as a list, and a function of it
```

`ls` alone, or with one folder, shows a table.

## Built-in commands and your system's programs

`ls`, `ps`, `tail`, `find`, `sort` and others are built in. With an option or an action that the
built-in one does not have, Endo runs the program of your system, also in files and in aliases:

```endo-prompt
ls -la
ps aux
tail -20 app.log
find . -name "*.o" -exec file {} \;
```

`rm`, `mv`, `cp`, `mkdir`, `touch` and `ln` change files, so they stay built in. They refuse an option
that they do not know; the message says to write the name in quotes, as in `"rm"`, to run the program
of your system.

A name that Endo does not know, such as a misspelled command, can come with a "did you mean".

## Here-strings and here-documents

`cmd <<< "text"` gives `text` and a line break to the input of `cmd`.

A here-document gives several lines to the input of a command:

```endo-prompt
cat <<EOF > greeting.txt
Hello, $USER.
EOF
```

- The text starts in the next line and ends at the first line that is only the word behind `<<`.
- `$NAME`, `${NAME}`, `$?` and `$(…)` are replaced in it. With the word in quotes, as in `<<'EOF'`, the
  text stays as it is.
- `<<-EOF` removes the tabs at the start of the lines.
- Behind `<<EOF`, its line can only go on with more of the command line: words, redirections, `|`,
  `&&`, `||`, `;`, `&` and further `<<`. What starts there ends there too: a string, a `$(…)`, and
  the command behind `|`, `&&` or `||`. There is no comment, no `\` at the end, no definition and no
  expression.
- Inside of brackets or `$(…)`, `<<EOF` is the last thing on its line:

```endo-prompt
git commit -m "$(cat <<'EOF'
Fix the parser
EOF
)"
```

A line that breaks one of these rules is refused as a whole, and none of its text runs as a command.
Here-documents exist at the prompt and in `endo -c`, not in files.

## Environment, exit and jobs

```endo-prompt
export GREETING=hello
export PATH=$PATH:/opt/bin
LC_ALL=C env                 # the variable for this command only
exit 3
```

`LC_ALL=C sort` is an error, since `sort` is built in; `LC_ALL=C "sort"` runs the program.

```endo-prompt
sleep 10 &                   # in the background
jobs
fg                           # bring it to the front
wait
```

Ctrl+Z stops the command in the front; `fg` or `bg` goes on with it. Ctrl+C counts from the moment you
press Enter, also while Endo is still checking the line.

If a job is stopped, `exit` and Ctrl+D do not leave the shell the first time, but name the stopped jobs. A
second time right after that leaves and ends them. Jobs that run in the background do not hold you up. Closing the terminal window ends background
jobs too. `a && b &` is an error.

## Aliases

An alias is a function with `...rest`. It takes words, as a command does:

```endo-prompt
let ll ...args = & ls -l ...args
ll notes.txt
```

With options such as `-l`, `ls` is the program of your system, also in an alias. Such a function
cannot stand in a pipe or before a redirect. Write the program there, or give the value of the
function to another one with `|>`.

## Several lines

Enter on an unfinished line begins a new line: inside a bracket or a quote, behind `|`, `&&` or `=`.
If the last line is indented, one more Enter runs it. That holds for a block, and for a list whose
last line closes the bracket with an indentation.

```endo-prompt
if true then
    println "one"
    println "two"

```

Shift+Enter or Alt+Enter adds a line in other places.

If a line is refused, the lines that belong to it, typed or pasted, do not run, and Endo says which.
The limit: over a slow connection, in a terminal without bracketed paste, a line that arrives after
the new prompt is there still runs.

## While you type

Ctrl+C gives up what you have typed, also over several lines, and shows an empty prompt. The text goes
into no history, and `$?` is 130. An open menu closes first, and a selection is copied.

Tab completes commands, names and `$NAME`. For a variable that looks like a secret, the name is shown
without its value. A completer in a file named like the command is loaded at the first Tab behind that
command.

## Directory configurations

A folder can have a file `.local-env.endo` that runs when you enter the folder, once you have allowed
it; see [Directory Configurations](configuration.md#directory-configurations).

## Coming from bash

| bash | Endo |
|---|---|
| A mistake ends the script or goes unnoticed | The whole line is checked first. With a mistake, nothing of it runs |
| `$x` is a shell variable | `let x = …` defines a value; write `(x)` in a command. `$x` is the environment |
| `x=3` | `let x = 3`, or `export x=3` for programs |
| `$((1 + 2))` | `(1 + 2)` |
| `${x:-y}` | `(env "x" ?\| "y")` |
| `` `cmd` `` | `$(cmd)` |
| `$1`, `$@` | parameters of a function |
| `[ -f x ]`, `[[ … ]]` | `test -f x`, or `File.exists "x"` |
| `! cmd`; `!ok` | `cmd \|\| …`; `not ok` |
| `if …; then … fi`, `for … do … done` | `if … then`, `for x in xs do`, with indented blocks |
| `alias ll='ls -l'` | `let ll ...args = & ls -l ...args` |
| `set X Y` | `export X=Y`; there are no shell options |
| `cat <<EOF # note` | the comment on a line of its own |
| `source setup.sh` | `source-env setup.sh`; `source` reads Endo files only |
| `import shot.png` runs ImageMagick | `& import shot.png`; `import` always reads a module |

Endo does not have some built-in commands of bash and zsh, such as `umask`, `pushd` or `trap`. For
each it says what to write.
