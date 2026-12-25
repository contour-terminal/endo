---
title: Effects
description: What a program says about what it does outside of itself, and about what may never end.
---

# Effects

A function that only computes gives the same result for the same arguments, and nothing else happens. Whatever else it
does is an *effect*. In Endo, files say which ones they have, and `endo check`, the editor and every run compare that
with what the code does. A script that does more than it says does not run.

<!-- tests/docs/effects.endo -->
```endo
uses console, fs.read, fs.write

/// How many lines a file has.
let countLines (path: str): result<i64, str>
    uses fs.read
  =
    let text = (File.readAll path)?
    Ok (length (lines text))

ignore (File.writeAll "a.txt" "one\ntwo\n")
println $"a.txt: {countLines "a.txt"}"
println $"no.txt: {(countLines "no.txt").isError}"
```

- The `uses` line of a script stands in front of the first statement and covers all of its top-level code.
- In a function, `uses` stands behind the type of the result. Whoever calls `countLines` reads files too.

## The Effects

| Effect | Covers | For example |
|---|---|---|
| `console` | input and output of the terminal, the clipboard | `println`, `clip` |
| `fs.read`, `fs.write` | files and folders | `File.readAll`, `& ls`, `& cmd > file` |
| `net` | the network | `fetch` |
| `process` | starting programs, sending signals | `& git status`, `exec` |
| `env` | environment variables, the working directory, user and host | `env "HOME"`, `~` |
| `clock`, `random` | the time and random numbers | `DateTime.now`, `rand` |
| `state` | what several parts of a program share and change | a `let mut` of the script that a function uses, `& cd`, `let export` |
| `diverge` | may never end | `while true do …` |
| `gc` | builds a value that can [reach itself](memory-model.md#values-that-reach-themselves) | a record of a `gc type` |
| `threads` | runs code on [several threads](threads.md) at once | `Thread.map` |
| `shared` | takes [locks](threads.md#locks); the number behind it is their lowest level, and without one it is only [`Atomic`](threads.md#numbers-without-a-lock) | `Lock.change`, in `uses shared 10` |

`uses none` says that there are none. It is a promise: nothing takes it back but a person.

**`process` includes all others except `state`, `gc`, `threads` and `shared`**, since a program from outside can do
anything. It cannot reach the variables and values of yours, though. And it is no excuse for a loop of your own that may never end: that needs `diverge`.

## Who Has to Say Something

| | |
|---|---|
| a script | its top-level code, in the `uses` line |
| an exported function of a module | itself, behind its type |
| the top-level code of a module | must have no effects, except for making a `let mut` or a `ref` with a plain value |
| a private function, and one in a script | nothing; its effects are found. If it says something, that has to be right |
| a directory config (`.local-env.endo`) | like a script. Without a right line it does not run |
| `init.endo` and files that it sources | like a script, but what is missing is a warning, and the file runs |
| a line at the prompt | nothing |

`endo check --fix` [writes](check.md#correcting-files) what is missing. It never adds anything to a `uses none`, to the
type of a parameter or a field, and it never writes `diverge` for a loop that nothing shows to end: what was promised, and
whether a loop is right, is for you to decide.

## Functions as Arguments and Results

<!-- tests/docs/effects_of_arguments.endo -->
```endo
uses console

let twice (f: i64 -> unit): unit =
    f 1
    f 2

let quiet (f: i64 -> i64 uses none): i64 = f 10

twice println
println (quiet (fun n -> n / 2))
```

- `twice` says nothing about `f`. So the effects of what it gets count for whoever calls `twice`: here the script prints.
- `uses none` in the type of `f` allows only functions without effects. `quiet println` is an error.
- A function that is given back, or that stands in a field, says in its type what it does: `(unit -> i64 uses random)`.

## Shared Data

A `ref` that stays inside of a function is nobody else's business. As soon as anything else can reach it, making and using
it has the effect `state`, and so has a `let mut` at the top level that a function uses.

Keeping a `ref` counts like using it. A function has `state` as soon as it mentions a value from outside of it that
holds a `ref`, even if it only reads another field, and so has a function that still lacks an argument but has got such
a value already. A `lazy` or `seq` cannot keep one at all, so take out before what it needs:

```endo
uses console, state

type Account = { owner: str; balance: ref<i64> }

let greeting (account: Account): lazy<str> =
    let owner = account.owner
    lazy ("Hello " + owner)

println (force (greeting { owner = "Ada"; balance = ref 0 }))
```

Only `state` counts in this way. A function that keeps `println` without calling it prints nothing.

A function that makes a text of a value of any type `'a` cannot get one that holds a `ref`: the text would read it, and the
type of the function could not say so. `show r` is an error, `show r.value` is not. In a signature that
`endo check --signatures` writes, this is `'a: refFree`.

A function that keeps a value of any type `'a` for later cannot get a `ref` either, nor a function with the effect `state`:
nothing in its type would say that the `ref` is still there. So `later r` is an error for
`let later x = fun () -> x`. In a signature, this is `'a: crosses`. A function that only passes the value on, for example
to `map`, takes every type.

## What Ends

A recursive function or a `while` loop that may never end has the effect `diverge`.

- **Shown to end:** a function that calls itself only with a *part* of what it got, such as the rest of a list or a branch
  of a tree, also through `map`, `filter`, `fold` or `for`. Nothing has to be written.
- **Waits for a proof:** a whole number that grows or shrinks by a fixed amount and that a condition looks at, as in
  `f (n - 1)` or `i <- i + 1`; and everything with a `decreases` that names what gets smaller. It is accepted, and
  `endo check` lists it with its place, since nothing has proven it yet.
- **Everything else** has the effect `diverge`: `f (n / 2)`, a counter that runs the wrong way, `while true do`. Write
  `decreases …` if something gets smaller, or `uses diverge`.

A `seq` may have no end, so going through one has the effect `diverge` too.

## `lazy` and `seq`

The body of a `lazy` or `seq` has no effects, since nobody could tell when they happen. Compute what is needed before, or
make it a function: `fun () -> …`.
