---
title: Commands in Files
description: Programs, pipelines, functions as stages, file name patterns, redirects, variables and exit codes in files.
---

# Commands in Files

In a file, a command starts with `&`. What stands behind it is read as in a shell, with a few differences that this
page lists. Commands at the prompt are described in the [shell overview](../shell/index.md), and what each built-in
command does under [Built-in Commands](../shell/builtins.md).

## Printing and Capturing

<!-- tests/docs/printing_and_capturing.endo -->
<!-- endo-no-check -->
```endo
uses console

& echo "to the terminal"
# => to the terminal

let output = (& echo "into a name")
println output
# => Ok "into a name"

let text = (& echo "only the text")?
println $"[{text}]"
# => [only the text]
```

- A command on a line of its own prints to the terminal. So does one that is the last line of a function, and the
  function then gives a `result<unit, Error>`.
- In parentheses, or as the value of a `let`, a command gives its output instead: `result<str, Error>`. One line
  break at the end of the output is removed.
- Output that is not valid UTF-8 cannot be captured; the result is an `Error`.
- The error output of a captured command still goes to the terminal, unless it is redirected.

A function that passes its arguments on makes a short name for a command:

<!-- endo-no-check -->
```endo
uses process, console

let gl ...args = & git log --oneline ...args

(gl "-n" "3")?
```

## Which Command Runs

A bare name is one of these built-in commands, or else an external program that is searched in `PATH`:

`basename`, `cal`, `cat`, `cd`, `clip`, `cp`, `cut`, `date`, `dirname`, `echo`, `find`, `grep`, `head`, `hostname`,
`kill`, `ln`, `ls`, `mkdir`, `mktemp`, `mv`, `nproc`, `pgrep`, `pidof`, `pkill`, `ps`, `pwd`, `read`, `realpath`,
`rm`, `set-user-var`, `sleep`, `sort`, `tail`, `tee`, `timeout`, `touch`, `tr`, `uname`, `uniq`, `wc`, `which`,
`whoami`

- The functions of the file never count; to use one, see [Functions as Stages](#functions-as-stages).
- `& cd dir` changes the working directory for everything after it, and must be the only command of its pipeline.
- `& read` takes one line of the input: `let name = (& read)?`.
- `.endo` scripts can be started like programs: `& ./other.endo`. Each runs in a process of its own.
- So can WebAssembly files, `& ./tool.wasm`, but they may do less than other programs: see
  [WebAssembly Programs](../shell/webassembly-programs.md).
- `bg`, `bind`, `dirconfig`, `exit`, `export`, `fg`, `history`, `jobs`, `set`, `source`, `source-env`, `unset` and
  `wait` are only available at the prompt. The error names the replacement where there is one, such as `let export`
  for `export`.

### Quoting the Program Path

A name in quotes, a path, or a computed text always means an external program: `& "ls" -l`, `& /bin/ls`,
`& $"{folder}/tool" x`.

## Arguments

<!-- tests/docs/arguments.endo -->
<!-- endo-no-check -->
```endo
uses console

let file = "my notes.txt"
let options = ["-n"; "5"]

& echo (file) $"old-{file}" ...options
# => my notes.txt old-my notes.txt -n 5

& echo "a b" 'c $d' e"f g"
# => a b c $d ef g

& echo f{1,2} {08..10} "{a,b}"
# => f1 f2 08 09 10 {a,b}
```

| Written | Becomes |
|---|---|
| `word`, `"a b"`, `'a b'` | one argument |
| `$"old-{file}"` | one argument with the value in it |
| `(expression)` | one argument, also if the text has spaces or is empty. The value is a text, a truth value or a number |
| `...list` | an argument for each element of a `list<str>`, so none for an empty one |
| `~`, `~/x`, `~bob` | the home directory |
| `*.c` | an argument for each file that matches, see [below](#file-name-patterns) |
| `a{,b}`, `{1..3}`, `{a..e}` | an argument for each alternative. `{08..10}` keeps the zeros |

- Without parentheses, a name is only a word: `& echo file` prints `file`.
- A value is never split at spaces and never read as a pattern.
- **A value is never an option of a built-in command.** See [below](#values-and-options).
- `$NAME`, `${…}`, `$(…)` and backticks are errors whose text shows what to write, for example
  `(env "HOME" ?| "default")`.
- One argument can become at most 10,000 words by its braces.
- A command goes on in the next lines if they are indented. There is no `\` at the end of a line.

### Values and Options

To a built-in command, an argument that starts with a value is data: `(file)`, also `("-rf")`, `$"{name}.txt"` and
`~/x`. It is never an option, never `--`, and never the `-` that stands for the standard input. So `& rm (file)` removes
the file `-rf` if `file` is `"-rf"`, and nothing else.

- What starts with text of the program can be an option: `-n`, `"-n"`, `$"--color={mode}"`, and the `-` in `{-,a}`.
- **A list passes options along**, as each element counts as a written word: `& ls ...options` with
  `let options = ["-l"]`. A list of file names that come from elsewhere goes behind a `--`: `& rm -- ...files`.
- Behind an option that takes a value, a word is that value: `& head -n (count) (file)`.
- At the prompt, the words of `$NAME` and `$(…)` are data too. `rm $(ls)` removes files, whatever their names are. To
  pass options from a command, write `ls ...(split " " $(…))`.
- `& ls ("-l")` looks for a file `-l`. Where the text is known, `endo check` and the editor warn about that. If the
  command fails, it says that the word comes from a value.
- Some built-in commands run the program of the system for an option that only that one knows, as `& grep -P (p) f`. It
  cannot tell a value from an option, so a value that it would take for something else, such as `-r`, is refused with
  exit code 2 before anything has run: write `./-r` for a file, and `...(["-r"])` for an option.
- In that case `ps` refuses every value, and `date` every one that is not behind an option that Endo's `date` knows, since
  the `date` of the system could set the clock with it. So `& date -r (file)` is refused too.
- `timeout` runs the program of the system, also for `& timeout 5 rm (file)`. Under the name of a built-in command, that
  program gets no value that it would take for an option either: this is refused in the same way.
- A function with `...args` gets a plain list. `ll (name)` with `let ll ...args = & ls -l ...args` can pass an option.

**A program from outside gets each value as it is.** With `& git log (file)`, a `file` such as `--output=/etc/x` is an
option to `git`, and that is a risk if the value comes from elsewhere. Write `--` in front of it if the program knows
that: `& git log -- (file)`.

### Comments

`// text` behind a command is a comment, and needs the space. `& a //note` and `& ls //` are errors, because
`//server/share` and a comment cannot be told apart. A path like this goes into quotes. `# text` is a comment too. A
line of a longer command with only `//` on it is a comment as well. A `//` inside of a word, as in
`https://example.org`, is part of the word.

## File Name Patterns

| Pattern | Matches |
|---|---|
| `*` | any characters of a name, but no `/` |
| `?` | one character |
| `[abc]`, `[a-z]` | one of these |
| `[!a-z]`, `[^a-z]` | one character that is none of these |
| `**` as a whole part of the path, as in `src/**/*.c` | any number of folders |

- **A pattern that matches nothing is an error**, and its command does not start: `no file matches '*.tmp'`. Many
  shells pass the text on instead. To pass the text itself, put it in quotes: `& find . -name "*.tmp"`.
- Names that start with `.` are only found by a pattern with that `.` in it. `**` does not follow symbolic links.
- The matches are sorted. One that starts with `-` is passed as `./-name`, so it cannot be taken for an option.
- Quoted text and values are always taken as they are: in `& ls $"{folder}"/*.c`, only the last part is a pattern,
  even if `folder` contains a `*`. If `folder` is empty, this is `/*.c`: test that first, above all with `rm`.
- `**` counts only if it is written in one piece as a whole part. `& ls $"{folder}"**` finds only names in one
  folder that start with the value. For all levels below it, write `& ls $"{folder}"/**`.
- Classes such as `[[:alpha:]]` do not exist.

## Pipelines

`|` connects the output of a command to the input of the next one. Each part between two `|` is called a stage. All
run at the same time, except that a [function](#functions-as-stages) divides them.

### Functions as Stages

<!-- tests/docs/function_stages.endo -->
<!-- endo-no-check -->
```endo
uses console

let shout (text: str): str = toUpper text + "!"

& echo "one two" | (replace " " "\n") | sort -r | (shout)
# => TWO
# => ONE!

let words = (& echo "one two" | (split " "))?
println words
# => ["one"; "two"]
```

- A function stands in parentheses. Without them, `lines` or `zip` would be the name of a program.
- It gets the whole text of the stages in front of it, without one line break at the end.
- If it gives a `str`, more stages can follow, and the next one is a command or another function. Otherwise it must
  be the last one.
- A pipeline that prints can end with a function that gives a `str` or `unit`. If the last function gives something
  else, put the pipeline in parentheses, as for `words`.
- If a command in front of it fails, the function is not called.
- The commands in front of a function have ended before it is called, and those behind it start after that.

## Redirects

| Written | Meaning |
|---|---|
| `< file` | reads from the file |
| `> file`, `>> file` | writes the output into the file, whose old content is lost; or adds it at its end |
| `2> file`, `2>> file` | the same for the error output |
| `2>&1` | sends the error output to where the output goes at this point |
| `&> file`, `&>> file` | both into the file |

They count from left to right: `> all.txt 2>&1` puts both into the file. The target stands on the same line as the
sign. It is one text, such as `> (path)` or `> $"{name}.log"`, and no pattern.

`<<<` and here-documents (`<<`) are only available at the prompt, see
[Here-strings and here-documents](../shell/prompt.md#here-strings-and-here-documents). `<(…)` and `>(…)` are not
available for now, neither in files nor at the prompt. In a file, read the input from a file, or from a command in
front of a `|`.

## Variables for a Command

Variables for one command stand in braces in front of it:

<!-- endo-no-check -->
```endo
uses process, console

let port = 8080

& { GREETING = "hi"; PORT = port; DEBUG = true } sh -c 'echo "$GREETING $PORT $DEBUG"'
# => hi 8080 true
```

- A value is a text, a truth value or a number, as for an argument in parentheses.
- Every external program of the pipeline gets the variables. Built-in commands do not see them, except that
  `timeout` passes them on. If no command could see them, that is an error.
- `let export NAME = value` sets a variable for everything after it:

<!-- endo-no-check -->
```endo
uses process, console

let export GREETING = "hi"

& sh -c 'echo "$GREETING"'
# => hi
```

`env "NAME"` reads a variable. It gives an `option`.

## Failure

A command fails if it ends with an exit code other than 0, was not found, or could not start. A pipeline fails if
one of its commands does; the error is the one of the last command that failed. A command that only ended because
the next one stopped reading, as in `& git log | head -n 5`, has not failed.

The error is the built-in record `Error` with `code` and `message`. Where it goes depends on where the command
stands:

| The command stands | An error |
|---|---|
| on a line of its own in a script | ends the script with the exit code of the command |
| on a line of its own in a function | ends the function, which gives the `Error`. So the function must give a `result` |
| on a line of its own in `try` | goes to the `with` |
| in parentheses, as a value, or as the last line of a function | is part of the `result` |

<!-- tests/docs/command_failure.endo -->
<!-- endo-no-check -->
```endo
uses process, console

let show (path: str): result<unit, Error> =
    & cat (path) 2> /dev/null
    println "shown"
    Ok ()

match show "no-such-file" with
| Ok _ -> println "fine"
| Error e -> println $"exit code {e.code}: {e.message}"
# => exit code 1: 'cat' failed with exit code 1

try
    & no-such-program
with
| Error e -> println $"exit code {e.code}: {e.message}"
# => exit code 127: 'no-such-program' was not found
```

A script that a command ends prints where:

```text
backup.endo:4:1: 'tar' failed with exit code 2
```

| Code | Why |
|---|---|
| 1 | a pattern matches nothing or is not valid, or captured output is not UTF-8 |
| 126 | a program or the file of a redirect cannot be opened |
| 127 | a program was not found |
| 128 + n | a program was ended by the signal n |
| any other | the exit code of the program itself |

If a pattern, a program that is missing or the file of a redirect is the reason, no command of the pipeline has
started. A function divides the pipeline here too: the commands in front of it have already run when those behind it
are looked at.

Some programs use the exit code as an answer. `grep` gives 1 if it finds nothing:

<!-- tests/docs/exit_code_as_answer.endo -->
<!-- endo-no-check -->
```endo
uses console

let has (word: str) (text: str): result<bool, Error> =
    match (& echo (text) | grep (word)) with
    | Ok _ -> Ok true
    | Error e when e.code == 1 -> Ok false
    | Error e -> Error e

println (has "two" "one two", has "four" "one two")
# => (Ok true, Ok false)
```

## Only at the Prompt

`&&`, `||`, `;` between commands, `cmd &`, `$?`, `<<<` and jobs are not available in files. In a file, each
command stands on a line of its own, and one that fails ends the rest, like `&&`. For `||`, use `try … with` or
`match`.
