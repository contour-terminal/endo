---
title: Memory and Open Files
description: Cells that are shared, files that must be closed, let use and let manual.
---

# Memory and Open Files

Memory is given back by itself. What a program has to know is which values can change, and which must be closed.

## What Can Change

Texts, numbers, lists, tuples, records and unions never change. So it makes no difference whether two names have the
same value or two equal ones. Only a [`let mut` and a `ref`](variables-and-bindings.md#names-that-change) can
change, and only a `ref` can be shared:

<!-- tests-strict/docs/shared_cells.endo -->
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

## Files That Must Be Closed

`File.open` gives a `FileHandle`, which has to be closed. In most programs, that happens by itself:

<!-- tests-strict/docs/open_files.endo -->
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
responsible.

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

There is a warning for a new file that no name takes: `| Ok _ -> …`, `ignore (File.open …)`, `(File.open …).isOk`,
or one that is passed directly to a function other than `File.close`. Nothing in the program closes such a file,
unless that function does. If a value is sometimes new and sometimes belongs to another name, an arm does not close
it, and there is a warning too.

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

`endo check` does not follow a file into every function. It does not know whether a function keeps or closes a file
that it takes as an argument. If such a function gives back a file itself, an arm closes its own file at the end, and
there is a warning, since the two could be the same. Nor does it notice that a local function gives out a file which it
uses without taking it as an argument.

For reading or writing a whole file at once, `File.readAll`, `File.writeAll` and `File.appendAll` need none of this.
See [Files](standard-library.md#files).
