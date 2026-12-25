---
title: Safety
description: How Endo proves with contracts and formal verification that a script is safe, before it runs.
---

# Safe Before It Runs

Most shells find out what is wrong with a script while it runs, with half of its work done. **Endo proves first, and runs
then.** `endo FILE` starts a script only if it is proven that

- no division is by zero, no index is outside of its list, and no whole number gets too large,
- every function is called as its contract asks, and gives what its contract says,
- everything ends, or the script says that it may go on for ever,
- no value with one owner is used after it was closed or given away,
- no thread changes what another one is looking at,
- the script does nothing to files, the network or other programs that it does not say.

If one of these is open, nothing of the script runs. Endo names the place, and often an example of what goes wrong.

This is formal verification: a proof for every input, and not a test with some of them. Endo does it by itself, with the
theorem prover [Z3](https://github.com/Z3Prover/z3), which comes with it.

## Contracts

A contract says what a function needs and what it gives:

<!-- tests/docs/proven_share.endo -->
```endo
uses console

/// What each person pays, and never more than there is to pay.
let share (total: i64) (people: i64): i64
    requires total >= 0 && people > 0
    ensures result >= 0 && result <= total
  = total / people

println (share 90 4)
# => 22
```

`requires` is what every caller has to make sure of. `ensures` is what they can count on. Both are proven, for all numbers
and not only for 90 and 4.

With `share 90 0`, there is no output, and no division by zero half way through:

```text
share.endo:9:10: this can break a 'requires' of the function (look first whether its condition holds)
endo: share.endo did not start, since it is not proven; the line 'without proof' in it lets it run with checks, and so does: endo --unproven share.endo
```

You write contracts where they say something. Without any, the rest is still proven: numbers, indices and divisions, and
that everything ends. [Contracts](language/contracts.md) has all of it, with a binary search that is proven to be right,
and what to do [when a proof is missing](language/contracts.md#when-a-proof-is-missing).

## Effects

A script says at its top what it does outside of itself. This one deletes a file, and does not say so:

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

So one line tells whether a script from somebody else writes files or uses the network. See [Effects](language/effects.md).

## One Owner

A type can say that each of its values has one owner. Then a value is closed once, at the end of its owner, and nobody
can use it after that or after it was given away:

<!-- tests/docs/used_after_handover.endo -->
<!-- endo-no-check -->
```endo
uses console

own type Job closed by Job.finish = { name: str }

module Job =
    let finish (job: own Job): unit = println $"finished {job.name}"

let send (job: own Job): unit = println $"sent {job.name}"

let work (): unit =
    let job = { name = "backup" }
    send job
    println job.name

work ()
```

```text
error: 'job' was handed over in line 12, so it cannot be used here
  fix: use it before, or let the function that got it give it back
```

This is a borrow checker without lifetimes to write. See [Ownership](language/ownership.md).

## Threads

[Systems Programming](examples/systems.md) shows all of this in programs that you can run.

A program can use [several threads](language/threads.md), and two mistakes that are hard to find elsewhere cannot be
written: a data race, since what a thread gets is a copy and nobody shares a variable, and a circle of locks whose levels
the source shows, since they are only taken in one order.

## When You Do Not Want a Proof

- **The prompt needs none.** What you type runs at once, and is checked while it runs. The same goes for `endo -c` and
  for session files such as `init.endo`.
- **A script can go without:** the line `without proof` in the file, or `endo --unproven FILE`. The same places are then
  checked while it runs, and a wrong one stops the script there.
- **Proven checks stay, too:** the running program still computes them, in case the prover itself is ever wrong.
  `endo --omit-proven-checks FILE` leaves them out, for speed.
- **A script can insist:** with `requires proof`, it never runs unproven, not even with `--unproven`.

## What a Proof Does Not Cover

A proof is about the program, and not about the world around it.

- A file can be missing and a server down. The program gets an `Error` for that, and has to handle it.
- A contract can say something else than you mean.
- A program that Endo starts, such as `git`, can do anything. The effect `process` tells that a script starts some.
- Memory can run out.
- Endo itself, Isoline and Z3 can have mistakes. Endo is young, so expect some.

[What Endo Promises](language/trust.md) lists what is checked, what is only trusted, and the holes that are known.

## Try It

[Proven Programs](examples/safety.md) has examples to change, such as a transfer of money that loses no cent.

```bash
endo check share.endo           # names, types, effects and owners
endo check --prove share.endo   # the proofs, too, and what is missing
endo share.endo                 # runs it, if it is proven
```

[Checking Files](language/check.md) explains what these print, and how to use them in CI.
