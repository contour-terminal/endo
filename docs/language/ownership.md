---
title: Ownership
description: Values with one owner, handing them over, lending them for a change, and buffers.
---

# Ownership

Most values in Endo can be shared freely, because they never change. Some things are not like that: a connection has to
be closed once, and a buffer that several parts of a program change is hard to understand. Such a value can have **one
owner**. `endo check` then makes sure, before the program runs, that

- nobody uses it after it has ended or was given away;
- it is closed exactly once, also when a function is left early;
- nobody changes it while somebody else is looking at it.

A program that uses none of the words on this page is not affected by its rules.

## One Owner

<!-- tests/docs/owned_job.endo -->
<!-- endo-no-check -->
```endo
uses console

own type Job closed by Job.finish = { name: str }

module Job =
    let finish (job: own Job): unit = println $"done {job.name}"

let read (job: Job): unit = println $"reading {job.name}"

let send (job: own Job): unit =
    let { name = name } = job
    println $"sent {name}"

let work (): unit =
    let first = { name = "a" }
    read first

let handOver (): unit =
    let second = { name = "b" }
    send second

work ()
handOver ()
```

`own type` says that each value has one owner. `closed by` names the function that ends a value; without it, only
memory is given back. That function takes one argument with `own`, and gives `unit`.

- **The owner is a name.** At the end of its block, the value is closed, without a word: normally, through `?`, by a
  failed check, by `exit` or by the first Ctrl-C. Several are closed in the reverse order. As with `let use`, nothing is
  closed if memory or stack runs out.
- **`own` at a parameter** takes the value over. The function closes it, or gives it on. The name of the caller is gone.
- **Without a word**, a parameter is only lent: the function looks at the value, and cannot keep it, store it or give it
  back.
- A value that is given away on some ways only is closed on the others.
- A value inside of a list, option, tuple or record that is only being made is lost if a check fails just then. The program
  ends in that case, and the system closes what it had open.
- A value that a call makes only for another one to look at, as in `size (open "a")`, ends when that call is over, also if
  the call fails. Everywhere else, it needs a name.
- Only the file that declares a type with `closed by` can take a value apart, as `send` does. Then nothing is left to
  close.

```text
error: 'second' was handed over in line 21
```

A record, a union or a list that holds a value with one owner has one owner itself. If it is declared, it has to say
`own type`, too. A `ref`, `lazy`, `seq` or `gc type` cannot hold one.

## Lending for a Change

<!-- tests/docs/lent_for_a_change.endo -->
<!-- endo-no-check -->
```endo
uses console

own type Point = { mut x: i64; mut y: i64 }

let swap (a: mut i64) (b: mut i64): unit =
    let old = a
    a <- b
    b <- old

let turn (p: mut Point): unit = swap (mut p.x) (mut p.y)

let mut p = { x = 2; y = 3 }
turn (mut p)
println (p.x, p.y)
```

A parameter with `mut` is lent for a change: the function works with the value as with a `let mut`, and the caller has
the new one when the call returns. The call says `mut`, too, so one can see where something changes. It works for every
type.

- Only a `let mut` or another parameter with `mut` can be lent like that, or a field of one.
- While a value is lent for a change, nothing else can use it. So `swap (mut n) (mut n)` is an error, but two different
  fields can be lent at once. An element of a list cannot.
- If the call fails, the caller's value stays as it was.
- A field declared with `mut` can be written in place: `p.x <- 5`. Only an `own type` can have such fields.

## Functions That Use an Owner

A function inside of a block can use the names around it. If one of them is an owner, or is only lent, the function must
not be there any longer than the value. So it can be called, or be given directly to a function that only calls it, such
as `each`. It cannot be stored or given back:

```text
error: this uses 'job', and can still be there when that has ended
```

It cannot give an outer owner away either, since it may run twice.

## Buffers

[Systems Programming](../examples/systems.md) has programs with buffers to run and change.

A `Buffer` holds values in a row, and changes in place. Adding one at the end, and access by index, take the same time
however many there are:

<!-- tests/docs/buffer.endo -->
<!-- endo-no-check -->
```endo
uses console

let mut numbers = Buffer.ofList [10; 20]
Buffer.append (mut numbers) 30
println (Buffer.get numbers 1)
println (Buffer.toList numbers)
println (Buffer.get numbers 7)
```

| Function | |
|---|---|
| `Buffer.make count value` | a buffer with the same value `count` times |
| `Buffer.ofList list`, `Buffer.toList buffer` | from a list, and as one |
| `Buffer.length buffer` | how many elements there are |
| `Buffer.get buffer index` | the element, or `None` if there is none at that index |
| `Buffer.set (mut buffer) index value` | puts a value there, and tells whether that index exists |
| `Buffer.append (mut buffer) value` | adds one at the end |
| `Buffer.pop (mut buffer)` | takes the last one out, or gives `None` |
| `Buffer.swap (mut buffer) first second` | exchanges two, and tells whether both exist |

No index can go wrong, so a program with buffers needs no proof about them.

Numbers and `bool` take only as many bytes as their type needs, so 1,000,000 values of type `u8` fit into 1 MB. Their
memory is used again as soon as the owner of the buffer ends. `Buffer.free buffer` ends one earlier.

## Not Available Yet

- Lending a variable at the top level of a module, or at the prompt, for a change, or giving it another value if that has
  one owner. Another file or line could change it at the same time. Have the value in a function, or in a script.
- Giving a value with one owner to a generic function that changes it, such as one with `mut 'a`. Write one for the type.
- A condition (`when`) on an arm that takes a value out of a new one. Test it in the arm, with `if`.
- Giving a value with one owner on from a `finally`, or from the condition of an arm.
- Handing over, at the prompt, a value that an earlier line has made. Do both in one function.
- Properties that use a value with one owner, and types of your own with parameters and `closed by`.
- A `Buffer` of values with one owner.
- Converting a value with one owner to another type, as in `Full buffer` with `type Full = Buffer<i64> where …`. Write the
  condition into its own type, or as a `requires`.
- In a condition, such as that of an `assert` or `requires`: handing a value over, changing it, or making one that has to
  be closed.
- `Thread.map` and `Thread.each` over a list of values with one owner, as threads get copies. Take out what they need
  before, or hand each value over with [`Thread.serve`](threads.md).
- A lambda that changes a `let mut` of the function around it. Give the value along as a parameter with `mut`, or use a
  `ref`.
- What a function with a `mut` parameter does to the value is not known to [`endo check --prove`](check.md) after the
  call.
- An open file (`FileHandle`) still follows the rules of [Memory and Open Files](memory-model.md).
