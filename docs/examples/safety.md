---
title: Proven Programs
description: Small programs with contracts that Endo proves before it runs them, and what it says when something is wrong.
---

# Proven Programs

`endo FILE` runs a script only if it is [proven](../safety.md) that nothing in it goes wrong. These programs show what that
gives you. Change one, and see what Endo says before anything runs.

## A Transfer That Loses Nothing

Whatever the amount: what one account loses, the other one gets, and none goes below zero.

<!-- tests/docs/proven_transfer.endo -->
```endo
uses console

/// Moves money in cents. What one account loses, the other one gets.
let transfer (source: mut i64) (target: mut i64) (amount: i64): unit
    requires amount >= 0 && amount <= source
    requires target >= 0 && target <= 1000000 && source <= 1000000
    ensures source + target == old source + old target
    ensures source >= 0
  =
    source <- source - amount
    target <- target + amount

let payDay (): unit =
    let mut savings = 10000
    let mut wallet = 550
    transfer (mut savings) (mut wallet) 2500
    println $"savings {savings}, wallet {wallet}"

payDay ()
```

It prints `savings 7500, wallet 3050`. `mut` lets a function change what the caller has, and `old` is what it was before.

**A mistake in the program.** With `target <- target + amount - 1`, a cent disappears each time. A test would have to look
for it. The proof does not go through, and names an example:

```text
transfer.endo:7:5: this can be false, for example with amount = 0
```

**A mistake in the call.** `transfer (mut savings) (mut wallet) 25000` wants more than there is:

```text
transfer.endo:16:5: this can break a 'requires' of the function
```

## A Price That Stays Right

<!-- tests/docs/proven_discount.endo -->
```endo
uses console

/// The price after a discount: never below 0, and never more than before.
let discounted (price: i64) (percent: i64): i64
    requires price >= 0 && price <= 1000000
    requires percent >= 0 && percent <= 100
    ensures result >= 0 && result <= price
  = price - price * percent / 100

for percent in [10; 25; 100] do
    println $"{percent} % off: {discounted 2000 percent}"
# => 10 % off: 1800
# => 25 % off: 1500
# => 100 % off: 0
```

With `110` in the list, the shop would pay its customers. Endo finds the value and the call:

```text
discount.endo:11:33: this can break a 'requires' of the function, for example with percent = 110
```

## A Search That Always Ends

A binary search is easy to get almost right. This one is proven to stay inside of the list, to end, and to find what was
asked for:

<!-- tests/docs/verified_search.endo -->
```endo
uses console

/// @return Where a value stands in a sorted list.
let search (xs: list<i64>) (wanted: i64): option<i64>
    ensures match result with
    | Some at -> 0 <= at && at < length xs && xs[at] == wanted
    | None -> true
  =
    let mut low = 0
    let mut high = length xs
    let mut found: option<i64> = None
    while low < high do
        invariant 0 <= low && low <= high && high <= length xs
        invariant match found with
        | Some at -> 0 <= at && at < length xs && xs[at] == wanted
        | None -> true
        decreases high - low
        let middle = low + (high - low) / 2
        if xs[middle] == wanted then
            found <- Some middle
            low <- high
        elif xs[middle] < wanted then low <- middle + 1
        else high <- middle
    found

let primes = [2; 3; 5; 7; 11; 13; 17; 19]

println (search primes 13)
println (search primes 4)
# => Some 5
# => None
```

The usual mistake is `low <- middle` instead of `low <- middle + 1`. Then it hangs, but only for some lists:

```text
search.endo:25:9: this can go on for ever, for example with wanted = 0, length xs = 1324, low = 1323, high = 1324
```

## A Job That Is Finished Exactly Once

Each `Job` has one owner. Endo finishes it at the end of that owner, unless it was handed over:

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

`first` is only lent to `read`, so it is finished at the end of `work`. `second` goes to `send`, which takes it apart. Using
`second` after that is an error before the script runs. See [Ownership](../language/ownership.md).

## A Script That Says What It Does

This one is refused, since it deletes a file and says only that it prints:

<!-- tests/errors/effect_undeclared_delete.endo -->
<!-- endo-no-check -->
```endo
uses console

let clean (path: str): unit = ignore (File.delete path)

clean "notes.txt"
println "done"
```

```text
error: this script uses fs.write, since it calls 'clean' in line 5
  fix: write: uses console, fs.write
```

See [Effects](../language/effects.md).

## Next

- [Safety](../safety.md): what is proven, and what a proof does not cover
- [Contracts](../language/contracts.md): all clauses, and what to do when a proof is missing
