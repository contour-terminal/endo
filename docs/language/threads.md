---
title: Threads
description: Running functions on several processors, without a data race and without a circle of locks.
---

# Threads

A program can use all processors of the computer. Endo makes sure before it runs that no thread changes something that
another one is looking at, and that no threads wait for each other in a circle.

## Many Calls at Once

`Thread.map` is `map`, but several calls run at the same time. The results have the order of the list:

<!-- tests/docs/threads_map.endo -->
```endo
uses console, threads

let rec fib (n: bigint): bigint
    decreases n
  =
    if n < 2 then n
    else fib (n - 1) + fib (n - 2)

println ([1; 6; 8; 10] |> Thread.map fib)
# => [1; 8; 21; 55]
```

| | |
|---|---|
| `Thread.map f xs` | calls `f` for each element and gives the results |
| `Thread.each f xs` | the same for a function without a result; the calls are in no certain order |
| `Thread.both f g` | runs two functions and gives both results as a tuple |

All three return when every call has. So no thread is left behind, and there is none to wait for or to forget. The effect
`threads` tells that a function uses some.

There are never more threads than processors. A function that runs on a thread can use `Thread.map` as well.

**When it pays:** for calls that take long, such as computing much or waiting for a server. For calls as small as `n + 1`,
nothing is gained, since everything that a thread gets and gives is copied.

## Serving

`Thread.serve count next work` is for values that come one after the other, such as the clients of a server. It calls
`next` again and again, until that gives `None`, and hands each value over to a call of `work` on another thread. No more
than `count` of them run at once. This is a web server:

<!-- examples/web_server.endo -->
<!-- endo-no-check -->
```endo
uses console, diverge, net, shared 0, threads

let zero: bigint = 0
let served = Lock.make zero

let page (path: str): str =
    let number =
        Lock.change served (fun (count: mut bigint) ->
            count <- count + 1
            count)
    $"Hello {path}, you are number {number}\n"

let answer (client: own Connection): unit =
    match Connection.path client with
    | Ok path -> ignore (Connection.answer client (page path))
    | Error reason -> println $"no request: {reason}"

let serve (port: i64): result<unit, str> =
    let server = (Server.listen port)?
    println $"http://127.0.0.1:{Server.port server}/"
    Thread.serve 8 (fun () -> Server.next server) answer
    Ok ()

let start (): result<unit, str> =
    let port = (parseI64 (args |> head |> Option.defaultValue "8080"))?
    serve port

match start () with
| Ok () -> ()
| Error reason -> println reason
```

A `Connection` has [one owner](ownership.md). Handing it over takes it away from the thread that has accepted it, so two
threads never use the same one. It is closed exactly once, at the end of `answer`: also if a check fails there, if no
answer was given, or if Ctrl-C comes before the call has begun.

| | |
|---|---|
| `Server.listen port` | opens a port at 127.0.0.1; with 0, one that is free, see `Server.port` |
| `Server.next server` | waits for the next client |
| `Connection.path client` | the path of the request, or an `Error` if none comes within 10 seconds |
| `Connection.answer client body` | sends the answer, and closes the connection |
| `Connection.answerBytes client buffer` | the same with the bytes of a `Buffer<u8>` |

HTTPS does not work yet, and nor does anything of a request but its path.

## What a Thread Can Use

A thread gets copies: of its argument, and of all names from outside that its function uses. So these can only be data:
numbers, texts, lists, tuples, records and cases. A `ref`, a `lazy`, a `seq`, an open file and a function cannot go to a
thread, nor come back from one. A value with one owner cannot be copied either; `Thread.serve` hands it over instead.

And nothing that runs on a thread can have the effect [`state`](effects.md#shared-data). This program does not run:

<!-- tests/errors/effect_thread_variable.endo -->
<!-- endo-no-check -->
```endo
uses console, state, threads

let mut total = 0

let add (n: i64): unit = total <- total + n

[1; 2; 3] |> Thread.each add
println total
```

```text
error: 'Thread.each' runs this on other threads, so it cannot use state
  fix: give out a result instead, and put the results together afterwards
```

`[1; 2; 3] |> Thread.map … |> sum` does what was meant here. `& cd` and `Env.set` have the effect `state` too, since all
threads share one working directory and one environment.

## Buffers Without a Copy

What crosses to a thread is copied, but the numbers of a [`Buffer`](ownership.md#buffers) are not: they stand in memory
that all threads share, so only their address crosses.

- **A function of `Thread.map`, `each`, `both` or `serve` can look at a buffer from outside.** It is lent to the threads
  until the call is over. Meanwhile, nobody can change it or end it, and `endo check` refuses a program that tries.
- **`Thread.serve` can hand a buffer over.** Then it belongs to the other thread, which can change it, and which ends it.

This goes for buffers of numbers and `bool`. One of texts cannot cross, and a thread cannot give a buffer back.

## Locks

Sometimes threads have to change something together. A `Lock` guards a value, and gives it to one function at a time:

<!-- tests/docs/threads_lock.endo -->
```endo
uses console, shared 0, threads

let zero: bigint = 0
let total = Lock.make zero

let add (n: bigint): unit = Lock.change total (fun (sum: mut bigint) -> sum <- sum + n)

[1..100] |> Thread.each (fun n -> add (bigint n))
println (Lock.read total (fun sum -> sum))
# => 5050
```

`Lock.read` gives a function the value, and `Lock.change` lets it change the value. There is no way to the value without
the lock, and none to forget to give the lock back.

### Levels

Two threads that each hold a lock and wait for the other's would wait for ever. So each lock has a level, and **whoever
holds a lock can only take one with a higher level.** `Lock.make` gives the level 0, and `Lock.at` one that you choose:

<!-- tests/docs/threads_levels.endo -->
```endo
uses console, shared 10

let zero: bigint = 0
let sold = Lock.at 10 zero
let journal = Lock.at 20 [""]

let sell (item: str): unit
    uses shared 10
  =
    Lock.change sold (fun (count: mut bigint) ->
        count <- count + 1
        Lock.change journal (fun (lines: mut list<str>) -> lines <- item :: lines))

sell "pen"
println (Lock.read journal (fun lines -> lines))
# => ["pen"; ""]
```

`uses shared 10` says that a function takes locks, and none with a level below 10. Inside of a program Endo finds that out
by itself, and `endo check --fix` writes it. The wrong order is an error before the program runs, also if there are other
functions in between:

<!-- tests/errors/effect_lock_order.endo -->
<!-- endo-no-check -->
```endo
uses console, shared 10

let stock = Lock.at 10 0
let journal = Lock.at 20 [""]

let sell (item: str): i64 = Lock.read stock (fun count -> count + byte_length item)
let again (item: str): i64 = sell item

println (Lock.read journal (fun lines -> lines |> map again |> sum))
```

```text
error: 'Lock.read' runs this while it holds the lock with level 20, so it cannot take one with level 10
  fix: give the lock that is taken second a higher level
```

While a lock is held, two more things are refused: starting threads, and whatever may never end.

The level is known if the lock has a name at the top level, and that is made with a number. For any other lock, such as a
parameter, the levels are compared when the program runs. A wrong order then stops the program, instead of letting it wait
for ever.

## Numbers Without a Lock

An `Atomic` is a whole number of a fixed size, or a `bool`, that several threads can change without a lock. It never makes
a thread wait, so it has no level: `uses shared` without a number is enough.

<!-- tests/docs/atomic.endo -->
```endo
uses console, shared, threads

let hits = Atomic.make 0

# At most 100, so the number always fits.
let count (): unit = ignore (Atomic.change hits (fun h -> if h < 100 then h + 1 else h))

[1..100] |> Thread.each (fun n -> if n % 3 == 0 then count ())
println (Atomic.get hits)
# => 33
```

| Function | What it does |
|---|---|
| `Atomic.make value` | a new one, whose memory stays in use until the program ends |
| `Atomic.get atomic`, `Atomic.set atomic value` | the value, and another one |
| `Atomic.change atomic f` | puts there what `f` makes of the value, and gives that |
| `Atomic.exchange atomic value` | puts a value there, and gives the one before |
| `Atomic.replace atomic old new` | puts `new` there only if `old` is there, and tells whether it was |

`Atomic.change` runs its function once more if another thread was faster, so that function cannot have effects. It is
checked like any other: if the number can get too large, that has to be ruled out, or a check fails as usual.

Two of them that belong together, such as a sum and a count, need a [lock](#locks): others could see one change without the
other.

## When Something Goes Wrong

- **An `Error` is a value** like any other: `Thread.map` gives a `list<result<…>>`.
- **A failed check** on one thread ends the program. The others are stopped as by Ctrl-C, so what stands behind their
  `finally` still runs, and the first failure is the one that is told.
- **Ctrl-C** stops all threads in the same way.
- **A change that is stopped in the middle** leaves the lock broken. Nobody gets to see half a change: whoever takes the
  lock afterwards is stopped as well.

## What Does Not Work Yet

- At the prompt and in session files, there is no `Thread`. Put it into a script or a module.
- The function has to be written at the call, or have a name at the top level. `let work f xs = Thread.map f xs` does not
  work.
- A module cannot make a lock, only a script can.
- In the [playground](../playground.md), the calls run one after the other.
- Waiting for a server, a program or a person can still take for ever. Levels are only about locks.
