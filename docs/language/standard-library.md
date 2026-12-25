---
title: Standard Library
description: The built-in functions and types.
---

# Standard Library

These functions are available in every file without an `import`. They are called like any other function:
`split "," text`. A name with a point, such as `File.readAll`, is written in full.

In the tables, the arguments stand in the order in which they are given. The last one is usually the value that the
function is about, so that it can come from a [pipe](operators-and-pipelines.md#the-pipe). What a function does
outside of itself is named under the table, for the [`uses` line](modules-and-imports.md#the-uses-line).

A file can define a function of the same name, which then hides the built-in one.

## Output

| Function | Meaning |
|---|---|
| `print x` | prints any value |
| `println x` | prints any value and a line break |
| `toText x` | the same as text |

`uses console` for `print` and `println`. A text prints as it is, and in quotes inside of another value.

## Any Value

| Function | Result |
|---|---|
| `ignore x` | nothing; drops the value |
| `not b` | the opposite of a `bool` |
| `fst pair`, `snd pair`, `trd triple` | a part of a [tuple](lists-and-collections.md#tuples) |
| `force x` | the value of a [`lazy`](lazy-evaluation.md) |

## Texts

<!-- tests/docs/text_functions.endo -->
<!-- endo-no-check -->
```endo
uses console

let text = "  Hello, World  "

println (trim text, toUpper "é is e", repeat 3 "ab")
# => ("Hello, World", "é IS E", "ababab")

println (contains "World" text, startsWith "He" text, replace "l" "L" "all")
# => (true, false, "aLL")

println (split "," "a,b,,c", join "+" ["a"; "b"])
# => (["a"; "b"; ""; "c"], "a+b")

println (lines "one\ntwo\n", graphemes "né")
# => (["one"; "two"], ["n"; "é"])

println (byte_length "né", codepoint_length "né", grapheme_length "né")
# => (3, 2, 2)

println (parseF64 "2.5", formatNumber "," 1234567)
# => (Ok 2.5, "1,234,567")
```

| Function | Result |
|---|---|
| `trim text` | without spaces, tabs and line breaks at both ends |
| `toLower text`, `toUpper text` | changes only the letters A to Z |
| `contains part text`, `startsWith part text`, `endsWith part text` | a `bool` |
| `replace old new text` | all places, from left to right |
| `split separator text` | the parts between the separators, also empty ones. With `""` as separator, the characters |
| `lines text` | the lines, without their ends. A line break at the end starts no further line |
| `join separator texts`, `concat a b`, `repeat n text` | one text |
| `graphemes text`, `codepoints text`, `bytes text` | the characters as a reader sees them; the numbers of the Unicode characters; the bytes in UTF-8 |
| `grapheme_length text`, `codepoint_length text`, `byte_length text` | how many of these there are |
| `parseI64 text`, `parseF64 text` | a `result` with the number. Spaces around it are an error, and so are `+4` and `0x1f`. `parseF64` takes `inf`, but not `nan`, `.5` and `5.` |
| `formatNumber separator n` | an `i64` with a separator between each three digits |

## Numbers

| Function | Result |
|---|---|
| `i64 x`, `u8 x`, `f64 x` and so on | [conversions](type-system.md#conversions) |
| `tryI8`, `tryI16`, `tryI32`, `tryI64`, `tryU8`, `tryU16`, `tryU32`, `tryU64`, `tryBigint` | the number as an `option`, `None` if it does not fit |
| `checkedAdd`, `checkedSub`, `checkedMul`, `checkedDiv`, `checkedMod`, `checkedNeg`, `checkedPow` | an `option`, `None` if the result does not fit |
| `wrappingAdd`, `wrappingSub`, `wrappingMul`, `wrappingDiv`, `wrappingNeg`, `wrappingPow` | only the bits that fit |
| `saturatingAdd`, `saturatingSub`, `saturatingMul`, `saturatingDiv`, `saturatingNeg`, `saturatingPow` | the nearest number that fits |
| `shiftLeft n by`, `shiftRight n by` | moves the bits. `shiftRight` keeps the sign. The program stops if `by` is negative, or not smaller than the number of bits |
| `abs n` | the number without its sign. For the smallest number of a type such as `i64`, the program stops, since the result does not fit |
| `max a b`, `min a b` | the larger or smaller of two values that [have an order](type-system.md#comparison), also texts, sizes and times. |
| `rand low high` | a random number, both ends included. Not for secrets |

The `checked…`, `wrapping…`, `saturating…` and `shift…` functions work on whole numbers of any fixed size. At a
division by zero and a negative exponent, the `checked…` functions give `None`, while the `wrapping…` and
`saturating…` ones stop the program.

`uses random` for `rand`.

## Lists

| Function | Result |
|---|---|
| `length xs`, `isEmpty xs` | the number of elements; whether there is none |
| `head xs`, `last xs`, `nth i xs` | an element, as an `option` |
| `tail xs`, `take n xs`, `drop n xs` | a part of the list |
| `map f xs`, `filter p xs`, `each f xs` | for each element |
| `fold start f xs`, `reduce f xs`, `sum xs`, `checkedSum xs` | one value from all |
| `find p xs`, `exists p xs`, `forall p xs` | looks for elements |
| `sort xs`, `sortBy key xs`, `reverse xs` | another order |
| `distinct xs`, `groupBy key xs` | equal elements |
| `append xs ys`, `flatten lists`, `zip xs ys` | from several lists. `append` is the same as `@` |
| `range a b`, `rangeStep a step b`, `charRange a b`, `replicate n x` | new lists |

[Lists and collections](lists-and-collections.md#functions) explains them. For sequences, there are `Seq.take`,
`Seq.toList` and `Seq.each`, see [Sequences](lazy-evaluation.md#sequences).

## Options

| Function | Result |
|---|---|
| `Option.map f x` | `Some (f value)`, or `None` |
| `Option.bind f x` | the same for an `f` that gives an `option` itself |
| `Option.defaultValue y x` | the value, or `y`; like `x ?\| y` |

`x.isSome` and `x.isNone`, and `r.isOk` and `r.isError` for a `result`, are of the type `bool`.

## Threads

| Function | Result |
|---|---|
| `Thread.map f xs`, `Thread.each f xs` | as `map` and `each`, with several calls at once |
| `Thread.both f g` | the results of two functions that run at once |
| `Lock.make x`, `Lock.at level x` | a lock that guards a value |
| `Lock.read lock f`, `Lock.change lock f` | gives `f` the value; lets `f` change it |
| `Atomic.make n`, `Atomic.get a`, `Atomic.set a n` | a whole number or `bool` that threads change [without a lock](threads.md#numbers-without-a-lock) |
| `Atomic.change a f`, `Atomic.exchange a n`, `Atomic.replace a old new` | change it, without losing what others do |

[Threads](threads.md) explains what a thread can use, and what the levels of locks are for.

## Files

| Function | Result |
|---|---|
| `File.readAll path` | the whole text, as a `result` |
| `File.writeAll path text`, `File.appendAll path text` | writes a new file or replaces an old one; writes at the end |
| `File.exists path` | a `bool` |
| `File.size path` | the number of bytes, as a `result` |
| `File.delete path` | removes a file or an empty folder. `Ok` as well if there was nothing |
| `File.open path mode` | an open file, as a `result`. The modes stand below |
| `File.readLine file` | `Ok (Some line)`, `Ok None` at the end, or an `Error` |
| `File.read file (mut buffer) most` | adds up to `most` bytes to a [`Buffer<u8>`](ownership.md#buffers), and tells how many there were |
| `File.write file buffer` | writes all bytes of a `Buffer<u8>` to a file that was opened with `"w"` or `"a"` |
| `File.close file` | closes it; see [Files that must be closed](memory-model.md#files-that-must-be-closed) |
| `ls path` | the entries of a folder, as a `result` with a list of `FileInfo`. The last part of the path can be a pattern, see below |

The errors are texts. `uses fs.read` for what reads, `fs.write` for what changes files; `File.open` needs both. The
text must be UTF-8, otherwise the result is an `Error`.

The modes of `File.open`:

- `"r"` reads a file that exists.
- `"w"` makes the file, and **empties it if it exists**.
- `"a"` writes at the end, and makes the file if it is missing.
- `"rw"` reads and writes a file that exists.

There is no function yet that writes to an open file. Use `File.writeAll` or `File.appendAll`.

A pattern in `ls "src/*.c"` differs from one in a [command](command-execution.md#file-name-patterns): `*` also finds
names that start with `.`, and if nothing matches, the list is empty.

A `FileInfo` has the fields `name`, `size`, `mode`, `mtime`, `isDir`, `isSymlink`, `target` and `path`.

| Function | Result |
|---|---|
| `isReadable mode`, `isWritable mode`, `isExecutable mode` | whether anybody may do that |
| `FileMode.owner mode`, `FileMode.group mode`, `FileMode.other mode` | the three numbers, such as 7, 5 and 5 |
| `FileMode.fromBits n`, `formatMode mode` | permissions from a number; as `rwxr-xr-x` |

## Paths

These functions look only at the text of a path, not at the files.

<!-- endo-no-check -->
```endo
uses console

println (Path.dirname "a/b/c.txt", Path.basename "a/b/c.txt")
# => ("a/b", "c.txt")

println (Path.join "a" "b", Path.normalize "a/./b/../c")
# => ("a/b", "a/c")
```

| Function | Result |
|---|---|
| `Path.join a b` | both paths together, or only `b` if that starts at the root |
| `Path.dirname path`, `Path.basename path` | without the last part, and `""` if there is only one; only the last part |
| `Path.normalize path` | without `.`, and without `..` where that can be told |
| `Path.isAbsolute path` | whether it starts at the root |
| `Path.separator`, `Path.delimiter` | `/` and `:`, on Windows `\` and `;` |
| `Path.temporary_directory ()` | the folder for temporary files. `uses env` |

Put paths together with `Path.join`. `$"{Path.dirname p}/new"` is `/new` for a path of one part.

On Windows, the results have `\` where the sample shows `/`.

## Sizes and Times

| Function | Result |
|---|---|
| `Size.fromBytes n`, `Size.fromKB n`, `Size.fromMB n`, `Size.fromGB n`, `Size.fromTB n` | a `Size` |
| `TimeSpan.fromMilliseconds n`, `TimeSpan.fromSeconds n`, `TimeSpan.fromMinutes n`, `TimeSpan.fromHours n`, `TimeSpan.fromDays n` | a `TimeSpan` |
| `formatTimeSpan t` | as `1m 30s` |
| `DateTime.now ()` | the current time |
| `DateTime.fromEpoch n` | the time `n` seconds after the start of 1970 |
| `formatDateTime n` | the same as text, such as `2023-11-14 22:13:20` |
| `sleep t` | nothing; waits |
| `time f` | how long `f ()` takes |

`uses clock` for `DateTime.now`, `sleep` and `time`. Literals such as `10MB` and `90s` are shorter, see [Sizes and
times](type-system.md#sizes-and-times). The text of a `DateTime` is in UTC, without a mark that says so; only what
the prompt shows on a terminal is [local time](../shell/prompt.md). A `DateTime` is in UTC and has the fields `year`, `month`, `day`, `hour`,
`minute`, `second` and `epoch`.

## Programs and the System

| Function | Result |
|---|---|
| `exec program arguments` | runs a program, as `result<unit, Error>`. Its output goes to the terminal |
| `exit n` | ends the script. Only at the top level of a script |
| `env name` | an environment variable, as an `option` |
| `Env.set name value` | nothing; sets one. A name that is not possible gives a message on the error output |
| `which name` | the path of a program, as an `option` |
| `ps ()` | the running processes, as a list of `ProcessInfo` |
| `Process.kill pid`, `Process.signal signal pid` | a `result`; asks a process to end, sends it a signal |

`uses process` for `exec`, `Process.kill` and `Process.signal`; `uses env` for `env`, `Env.set`, `which` and `ps`;
`which` also needs `fs.read`, and `Env.set` also `state`, since all parts of a program share the environment. A `ProcessInfo` has the fields `pid`, `ppid`, `user`, `cpu`, `mem` and `command`.

Mostly, a [command](command-execution.md) is the shorter way to run a program.

## JSON

<!-- tests/docs/json.endo -->
<!-- endo-no-check -->
```endo
uses console

let text = '{ "name": "endo", "tags": [{ "id": 1 }, { "id": 2 }] }'

println (Json.query ".name" text)
# => Ok ["endo"]

println (Json.query ".tags[].id" text, Json.query ".tags[1].id" text)
# => (Ok ["1"; "2"], Ok ["2"])

println (Json.query ".missing" text)
# => Ok []
```

`Json.query path text` gives all values at a path, as texts, in a `result`. `.name` is a field, `[]` all elements of
a list and `[1]` one of them, counted from 0. Objects and lists at the end of the path are left out. If nothing is
there, the list is empty. A wrong path or a text that is no JSON is an `Error`.

## Network

| Function | Result |
|---|---|
| `fetch url` | downloads into a file in the working directory, and gives its name as a `result` |
| `httpServe port f` | answers HTTP requests to this computer until it is interrupted. `f` gets the path and gives the body |

`uses net, fs.write` for `fetch`, and `uses net, console, diverge` for `httpServe`.

## Markdown

| Function | Result |
|---|---|
| `markdown text` | the text as a value of the type `Markdown` |
| `Markdown.render m` | nothing; prints it with colors, if the output is a terminal. `uses console` |
| `Markdown.toHtml m`, `Markdown.toText m` | as HTML; without the signs for its formatting. HTML in the text is not escaped |

## Completions

`Completion.register`, `Completion.entry`, `Completion.described`, `Completion.detailed` and `Completion.text` are
for completers, see [Completions](../shell/completions.md). `Completion.register` needs `uses state`.

## For Patterns of Commands

`Command.quote text` puts a `\` in front of the signs of a pattern, `Command.home user` gives a home directory
(`uses env`), and `Command.endLine text` adds a missing line break. Commands use them by themselves; a program
rarely needs them.

## Not There

There are no functions for the square root, logarithms and the like, for regular expressions, and for writing JSON.
For many tasks, a [command](command-execution.md) such as `grep` helps.
