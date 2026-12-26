---
title: Memory and Open Files
description: Cells that are shared, files that must be closed, let use and let manual.
---

# Memory and Open Files

Memory is given back by itself. What a program has to know is which values can change, and which must be closed.

A script counts who uses a value, and gives its memory back as soon as nobody does. So it does not stop now and
then to look for memory, as with a garbage collector. The only exception are
[values that reach themselves](#values-that-reach-themselves). The prompt still has a collector.

A program can also say that a value has one owner, which `endo check` then watches over: see [Ownership](ownership.md).

## What Can Change

Texts, numbers, lists, tuples, records and unions never change. So it makes no difference whether two names have the
same value or two equal ones. Only a [`let mut` and a `ref`](variables-and-bindings.md#names-that-change) can
change, and only a `ref` can be shared:

<!-- tests/docs/shared_cells.endo -->
<!-- endo-no-check -->
```endo
uses console

type Account = { owner: str; balance: ref<i64> }

let account = { owner = "Ann"; balance = ref 10 }
let same = account
let copy = { account with balance = ref account.balance.value }

same.balance <- 25

println (account.balance.value, copy.balance.value)
# => (25, 10)

println account
# => { owner = "Ann"; balance = ref 25 }
```

- A `let mut` belongs to one name. Another name for its value keeps that value.
- A `ref` is a cell. Whoever has it sees each change, also through a record or a list that it is in.

## Values That Reach Themselves

Through a `ref`, a value can lead back to itself: a node that knows the next one, whose next one is the first again.
Such a type is marked with `gc`, for "garbage collected":

<!-- tests/types/gc_type.endo -->
<!-- endo-no-check -->
```endo
uses console, state, gc

gc type Node = { name: str; next: ref<option<Node>> }

let last: Node = { name = "b"; next = ref None }
let first: Node = { name = "a"; next = ref (Some last) }

last.next <- Some first
```

- Without the mark, `endo` refuses the type, and says through which field or case it reaches itself.
- A mark that is not needed is an error too. A type such as `{ label: ref<str>; children: list<Tree> }` needs none: a
  `ref<str>` leads nowhere.
- If several types lead to each other through a `ref`, each record and union of them needs the mark.

Counting alone would never give the memory of such values back. So a script that has some looks for them now and then,
and only among values that a `ref` leads to. To do without it, refer to other values by a number or a name instead of a
`ref`.

`endo --memory=collected FILE` runs any script with the collector. If a script then does something else than without the
option, that is a mistake in Endo: please [report it](https://github.com/contour-terminal/endo/issues).

## Files That Must Be Closed

`File.open` gives a `FileHandle`, which has to be closed. In most programs, that happens by itself:

<!-- tests/docs/open_files.endo -->
<!-- endo-no-check -->
```endo
uses console, env, fs.read, fs.write

let path = Path.join (Path.temporary_directory ()) "endo-docs-open-files.txt"

let writeSample (): result<unit, str> = File.writeAll path "first\nsecond\n"

let firstLine (): result<option<str>, str> =
    let use file = (File.open path "r")?
    File.readLine file

println (writeSample ())
# => Ok ()

println (firstLine ())
# => Ok Some "first"

match File.open path "r" with
| Ok file -> println (File.readLine file)
| Error message -> println message
# => Ok Some "first"

println (File.delete path, File.exists path)
# => (Ok (), false)
```

**`let use`** closes its value at the end of the block, in whatever way the block ends: normally, through `?`, by a
failed check, by `exit` or by Ctrl-C. Several are closed in the reverse order. Nothing is closed by the program if
memory or stack runs out, or if the process is killed.

**An arm** of a `match` or `try` closes what it takes out of a new value, such as the `file` in `| Ok file -> …`,
unless it gives it on, see [below](#giving-a-file-on). If the value belongs to another name, that name stays
responsible. **A `for`** closes each file of a new list at the end of its round. If `break` or `?` leaves the loop, the
files behind that one stay open.

A value is new if it comes from `File.open`, or from a function whose every result is new. `endo check` finds this out
from the body of the function, also for one of another module.

`endo check` reports a name that holds an open file and is bound with neither `let use` nor `let manual`:

```text
error: this value must be closed
  --> log.endo:2:9
  |     let file = (File.open path "r")?
            ^^^^
  fix: write 'let use', or 'let manual' if something else closes it
```

- A function can give back a file that it does not name, or that it binds with `let manual`. The caller is then
  responsible for it.
- An open file cannot be put into a `ref`, and a name cannot hold a `result` or record with one inside. Take it out
  with `match` or `?`.
- Using a file that is closed already is an `Error` when the program runs, not when it is checked.

Endo closes a file by itself only if it is sure that nothing else has it. If it is not sure, it closes nothing, and
there is a warning: `nobody is known to close 'file'`. A file that stays open is a nuisance, but one that is closed
while it is in use loses data. The warning comes for

- a value that is sometimes new and sometimes belongs to another name;
- what a function gives that is a parameter, a `let mut`, or a part of a record, list or tuple, since nobody knows
  what it does;
- a file that such a function in a record, list or tuple can give out;
- a file next to code that may use it, as in `| Some (file, lines) -> lines` for a `seq` of its lines: they are read
  after the arm;
- a file that a function may keep: `let save cell file = cell.value <- seq { yield (File.readLine file) }` puts code
  that reads it into a `ref`, `Completion.register` keeps the function that it gets, and nobody knows what a function
  does that is a parameter, as in `| Ok file -> work file`. That also holds for a function that keeps a file and gives
  it back, and for a guard: `| Ok file when test file -> …`;
- a file that a function may leave out or give several times, such as `filter`, `head`, `xs[0]` and `replicate`;
- a name for one of several files, as in `let manual k = if wanted then a else b`, if it is given on;
- a file that a function which is passed on gives, as in `map (fun n -> (n, file)) [1; 2]`;
- what an arm of a `try` takes out of an `Error`;
- the files of a list that a `for` goes through, if one of the above holds for the list.

What Endo has found out about a function stands in its hover in the editor, and in the file that
[`endo check --signatures`](check.md#signatures) writes: `may keep 'h'`, `gives 'h' to 'work', which may keep it`, `gives a new value: whoever calls it closes it` or
`who closes the result is not known`. If there is no line about a result that can hold a file, that belongs to a name or
comes from an argument.

There is also a warning for a new file that no name takes: `| Ok _ -> …`, a `_` behind arms that do not take the file,
`ignore (File.open …)`, `(File.open …).isOk`, or one that is passed directly to a function other than `File.close`.
Nothing in the program closes such a file, unless that function does. `for r in map openLog folders do match r with …`
has one, too: the arms only look at what belongs to `r`. Open each file inside of the loop instead.

A `let use` closes its value in any case. If that belongs to a name outside of the function, such as `log` at the top
level, there is a warning, since others can still use it.

So a function that lends a file to another one closes it with `let use`:

<!-- endo-no-check -->
```endo
let withFile (path: str) (work: FileHandle -> 'a): result<'a, str> =
    let use file = (File.open path "r")?
    Ok (work file)
```

There is no warning for this, nor if `File.close file` stands on each way through the body. But nobody checks what `work`
does with the file: `withFile path (fun file -> file)` gives a file that is closed, and one that `work` keeps is closed,
too.

**`let manual`** says that the program closes the value itself, with `File.close`. `endo check` does not test
whether it does. It counts these places in the line `manual resources`, so that they can be looked at.

### Giving a File On

An arm does not close a file that its body gives on. The caller is then responsible for it:

<!-- endo-no-check -->
```endo
let openLog (folder: str): result<FileHandle, str> =
    match File.open (Path.join folder "log.txt") "r" with
    | Ok file -> Ok file
    | Error message -> Error $"no log: {message}"
```

- This has to hold for every way through the body. In `if wanted then Some file else None`, the file is given on
  only sometimes, which is an error. Write `File.close file` in front of the `None`.
- While the arm still has the file, nothing may leave the body early, such as `?`, `exit` or a command on a line of
  its own. That is an error too. Take apart with `match` what could leave with `?`.
- On no way through the body may the file be closed already where it is given on, as after
  `if done then File.close file`. Close it only on the ways that do not give it on.
- A file has one owner, so it is given on once: `Some (file, file)` is an error.
- The value of a `let use` is always closed at the end of its block, so giving it out is an error. Write
  `let manual` if the caller is to close it.
- Code that runs later cannot use a file that is closed by then: giving out a `fun`, `seq` or `lazy` that uses it is
  an error. Read what is needed into a list first, or give the file out too.

All this also holds for another name of the file, as `log` in `match file with | log -> …`, and for what a function
only passes on, as `id file` does.

`endo check` knows from the body of a function which of its arguments it gives back. So in `match checked file with
| Ok log -> …`, `log` is another name of `file` if `checked` gives back the file that it takes. It also knows whether a
function may keep one of them, or code that uses it. It does not know whether a function closes a file that
it takes as an argument.

For reading or writing a whole file at once, `File.readAll`, `File.writeAll` and `File.appendAll` need none of this.
See [Files](standard-library.md#files).
