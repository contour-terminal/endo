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

`ls` alone, or with one folder, shows a table. With `-l` or other options it is the program of your
system.

## Here-documents

```endo-prompt
cat <<EOF
home is $HOME
EOF
cat <<'EOF'
$HOME stays as written
EOF
cat <<< "one line"
```

`<<-EOF` removes the tabs at the start of the lines. A here-document is possible for the first command
of a pipe, and one per command.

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

Closing the terminal window ends background jobs too. `a && b &` is an error.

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

Enter on an unfinished line begins a new line: inside a bracket or a quote, behind `|`, `&&` or `=`,
or in a here-document. A block that is indented goes on until an empty line:

```endo-prompt
if true then
    println "one"
    println "two"

```

Enter on the empty line runs it. Shift+Enter or Alt+Enter adds a line in other places.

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
| `source setup.sh` | `source-env setup.sh`; `source` reads Endo files only |
| `import shot.png` runs ImageMagick | `& import shot.png`; `import` always reads a module |

Endo does not have some built-in commands of bash and zsh, such as `umask`, `pushd` or `trap`. For
each it says what to write.
