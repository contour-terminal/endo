---
title: Lazy Evaluation
description: Values that are computed when they are needed, and sequences.
---

# Lazy Evaluation

Normally a value is computed where it is defined. There are two exceptions: `lazy` and `seq`.

## Lazy Values

<!-- tests-strict/docs/lazy_values.endo -->
<!-- endo-no-check -->
```endo
uses console

let answer = lazy {
    println "computing"
    42
}

println answer
# => <lazy>

println (force answer)
# => computing
# => 42

println (force answer)
# => 42
```

- `lazy (expression)` or `lazy { … }` gives a value of the type `lazy<'a>`. Nothing is computed yet.
- `force x` computes it the first time, and gives the same value again after that.
- A `lazy<i64>` is no `i64`: `answer + 1` is an error, `force answer + 1` works.
- Printing one shows `<lazy>`, and does not compute it.
- Lazy values cannot be compared.
- Its body uses the names around it, but no `let mut` of the function it stands in. `?` and commands are not allowed
  in it.
- A `lazy` value whose body needs that value itself stops the program.

The body is meant to have no effects, which `endo check` does not test yet. This sample prints in it only to show
when it runs.

## Sequences

A sequence gives its elements one after another, each when it is asked for. So it can be without an end.

<!-- tests-strict/docs/sequences.endo -->
<!-- endo-no-check -->
```endo
uses console, diverge

let rec from (n: bigint): seq<bigint> = seq {
    yield n
    yield! from (n + 1)
}

println (from 5 |> Seq.take 3)
# => [5; 6; 7]

let odd = seq {
    for n in from 1 do
        if n % 2 == 1 then yield n
}

for n in odd do
    if n > 5 then break
    println n
# => 1
# => 3
# => 5
```

- `seq { … }` gives a `seq<'a>`. `yield x` gives an element, `yield! other` all elements of another sequence.
- The body can have `let`, `if`, `for` and `while`. `?` and commands are not allowed in it.
- Unlike a `lazy` value, a sequence remembers nothing. Each use runs it from the start.
- `for` goes through a sequence, and `break` stops asking for more.
- Printing one shows `<seq>`.

There are three functions:

| Function | Result |
|---|---|
| `Seq.take n s` | a list of the first `n` elements, or of all if there are fewer |
| `Seq.toList s` | a list of all elements. Never ends for a sequence without an end |
| `Seq.each f s` | nothing; calls `f` for each element |

`map`, `filter` and the other [functions for lists](lists-and-collections.md#functions) do not take a sequence. Make
a list first, as in `s |> Seq.take 10 |> map f`, or write the step into a sequence of its own, like `odd` in the
sample.

Since a sequence may have no end, running one has the effect `diverge`. It belongs into the [`uses`
line](modules-and-imports.md#the-uses-line); that is not checked yet.
