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
failed check, by `exit` or by Ctrl-C. Several are closed in the reverse order.

**An arm** of a `match` or `try` closes what it takes out of a new value, such as the `file` in `| Ok file -> …`. If
the value belongs to another name, that name stays responsible.

`endo check` reports most values that nobody closes:

```text
error: this value must be closed
  --> log.endo:2:9
  |     let file = (File.open path "r")?
            ^^^^
  fix: write 'let use', or 'let manual' if something else closes it
```

- The value of a `let use` cannot be the result of its block, since the caller would get a closed file. That is an
  error.
- A function can give back a file that it does not name, or that it binds with `let manual`. The caller is then
  responsible for it.
- An open file cannot be put into a `ref`, and a name cannot hold a `result` or record with one inside. Take it out
  with `match` or `?`.
- Using a file that is closed already is an `Error` when the program runs, not when it is checked.

**`let manual`** says that the program closes the value itself, with `File.close`. `endo check` does not test
whether it does. It counts these places in the line `manual resources`, so that they can be looked at.

For reading or writing a whole file at once, `File.readAll`, `File.writeAll` and `File.appendAll` need none of this.
See [Files](standard-library.md#files).
