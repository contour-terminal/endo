---
title: Systems Programming
description: Owners, buffers, threads, locks, atomics and bytes in Endo, in small programs that are proven before they run.
---

# Systems Programming

Endo is a language for systems and servers, too. Values can have one owner, numbers can stand close together in memory, and
threads can share them. What usually goes wrong with that is found before the program starts: something is used after its
end, closed twice or never, or changed by one thread while another one looks at it.

These programs are [proven](../safety.md) like all others. Those without files have a link that opens them in the
[playground](../playground.md): press Run there, change something, and see what Endo says.

| Program | What it shows |
|---|---|
| [A device that is always switched off](#a-device-that-is-always-switched-off) | one owner, lending, handing over |
| [Pixels in place](#pixels-in-place) | a buffer that changes where it is |
| [One buffer, four threads](#one-buffer-four-threads) | sharing without a copy |
| [One value, many threads](#one-value-many-threads) | a lock |
| [Counting without a lock](#counting-without-a-lock) | an `Atomic` |
| [Copying a file](#copying-a-file) | bytes of any kind |
| [A web server](#a-web-server) | all of it together |

## A Device That Is Always Switched Off

`own type` gives each value one owner, and `closed by` says how it ends. Nobody has to remember to call it.

<!-- tests/docs/systems_owner.endo -->
```endo
uses console

/// Something that has to be switched off again.
own type Device closed by Device.close = { name: str }

module Device =
    let open (name: str): Device =
        println $"open {name}"
        { name = name }

    let close (device: own Device): unit = println $"close {device.name}"

/// Only looks: the caller still has the device.
let useOnce (device: Device): unit = println $"{device.name} was used"

/// Takes it over, so it ends here.
let give (device: own Device): unit = println $"{device.name} goes to the kitchen"

let evening (): unit =
    let oven = Device.open "oven"
    let lamp = Device.open "lamp"
    useOnce lamp
    give oven

evening ()
```

[Open it in the playground](../playground.md#example=ownership){ .md-button }

`useOnce` is only lent the lamp. `give` has `own` at its parameter, so it takes the oven over, and there it ends. The lamp
ends with `evening`, whose name for it goes away.

**What does not start.** Use the oven after `give oven`, and Endo says which line gave it away. Nothing has run by then:

```text
error: 'oven' was handed over in line 23, so it cannot be used here
```

[Ownership](../language/ownership.md) has all the rules. There are no lifetimes to write.

## Pixels in Place

A list never changes; a `Buffer` does. A `u8` takes one byte in it, so a million pixels take a megabyte.

<!-- tests/docs/systems_buffer.endo -->
```endo
uses console

/// Makes each pixel brighter, in place. 255 is the brightest.
let brighten (pixels: mut Buffer<u8>) (by: u8): unit =
    for i in 0..Buffer.length pixels - 1 do
        match Buffer.get pixels i with
        | Some value ->
            let sum = i64 value + i64 by
            let brighter =
                if sum > 255 then u8 255
                else u8 sum
            ignore (Buffer.set (mut pixels) i brighter)
        | None -> ()

let run (): unit =
    let mut pixels: Buffer<u8> = Buffer.ofList [210; 230]
    Buffer.append (mut pixels) 5
    brighten (mut pixels) 40
    println (Buffer.toList pixels)
    println (Buffer.length pixels)
    println (Buffer.get pixels 0)

run ()
```

[Open it in the playground](../playground.md#example=buffers){ .md-button }

`mut` stands at both ends: at the parameter, and at the call. So one can see at the call that `pixels` changes. No index
can go wrong, since `Buffer.get` and `Buffer.set` say whether it exists.

## One Buffer, Four Threads

Each thread counts a quarter. The million numbers are not copied: the threads are lent the buffer until all of them are
done.

<!-- tests/docs/systems_threads.endo -->
```endo
uses console, threads

/// How many ones there are in a quarter of the numbers.
let countIn (numbers: Buffer<u8>) (quarter: i64): i64
    requires quarter >= 0 && quarter < 4
  =
    let mut found = 0
    for i in quarter * 250000..quarter * 250000 + 249999 do
        invariant found >= 0 && found <= i - quarter * 250000
        if Buffer.get numbers i == Some 1 then found <- found + 1
    found

let numbers: Buffer<u8> = Buffer.make 1000000 1
println ([0; 1; 2; 3] |> Thread.map (fun quarter -> countIn numbers quarter))
```

[Open it in the playground](../playground.md#example=threads){ .md-button }

**What does not start.** Let a thread change or end the buffer that the others look at:

```text
error: 'numbers' is from outside of this function, which can run more than once, so it cannot be handed over here
```

## One Value, Many Threads

What several threads change stands behind a lock. One gets to it only through a function, so nobody can forget to take the
lock or to give it back.

<!-- tests/docs/systems_lock.endo -->
```endo
uses console, shared 0, threads

let basket: Lock<list<str>> = Lock.make []

["pear"; "apple"]
    |> Thread.each (fun fruit ->
        Lock.change basket (fun (inside: mut list<str>) -> inside <- fruit :: inside))
println (sort (Lock.read basket (fun inside -> inside)))
println (Lock.read basket (fun inside -> length inside))
```

[Open it in the playground](../playground.md#example=locks){ .md-button }

`shared 0` in the first line is the lowest level of the locks. Whoever holds one can only take another with a higher level,
so threads never wait for each other in a circle. See [Levels](../language/threads.md#levels).

## Counting Without a Lock

For a single number, an `Atomic` is enough. No thread ever waits for it.

<!-- tests/docs/atomic.endo -->
```endo
uses console, shared, threads

let hits = Atomic.make 0

# At most 100, so the number always fits.
let count (): unit = ignore (Atomic.change hits (fun h -> if h < 100 then h + 1 else h))

[1..100] |> Thread.each (fun n -> if n % 3 == 0 then count ())
println (Atomic.get hits)
```

[Open it in the playground](../playground.md#example=atomics){ .md-button }

The limit is there for a reason: without it, the number could get too large at some time, and the program does not start.

## Copying a File

The bytes go into a `Buffer<u8>` and out of it, whatever they are. `let use` closes both files on every way out, also when
`?` leaves the function with an error.

<!-- tests/docs/systems_bytes.endo -->
```endo
uses console, env, fs.read, fs.write, diverge

/// Copies a file in pieces of 64 KB, and tells how many bytes there were. Both files are closed on every way out.
let copy (source: str) (target: str): result<i64, str>
    uses fs.read, fs.write, diverge
  =
    let use from = (File.open source "r")?
    let use into = (File.open target "w")?
    let mut going = true
    while going do
        let mut piece: Buffer<u8> = Buffer.make 0 0
        let count = (File.read from (mut piece) 65536)?
        (File.write into piece)?
        going <- count == 65536
    File.size target

let directory = Path.temporary_directory ()
let source = Path.join directory "endo-copy-source.txt"
let target = Path.join directory "endo-copy-target.txt"

let run (): result<i64, str> =
    (File.writeAll source (repeat 150000 "x"))?
    println (copy source target)
    let size = File.size target
    (File.delete source)?
    (File.delete target)?
    size

println (run ())
```

This one needs an installed Endo, since a browser has no files.

## A Web Server

A server hands each client over to a thread, which answers it. A connection has one owner, too: it is closed exactly once,
even if the answer fails. [Serving](../language/threads.md#serving) explains such a program step by step, and
[`web_server.endo`](https://github.com/contour-terminal/endo/blob/master/examples/web_server.endo) is a complete one.

## What Is Not There Yet

- Texts in a buffer cannot be shared by threads, only numbers and `bool`.
- Types of your own that have parameters cannot be `closed by` a function.
- Other values, such as lists and texts, are counted in a script and given back as soon as nobody uses them. At the
  prompt, a garbage collector frees them.
- Functions of C and C++ libraries cannot be called yet, nor hardware be used directly. Both are
  [planned](https://github.com/contour-terminal/endo/issues/303).
- There is no compiler to a native program of its own yet ([#206](https://github.com/contour-terminal/endo/issues/206)).
