# Threads, Shared Memory, Counting and Our Own Collector (endo#280, Stages c to f) Implementation Plan

> **For agentic workers:** do one task after the other, each with tests first. Steps use checkboxes.

**Goal:** Endo programs use several processors without a data race and without a circle of locks, both shown before they
run. Later, programs that do not say `gc` never run a collector, if a trial shows that this pays.

**Design:** [ownership, threads and memory](../specs/2026-12-24-ownership-and-threads-design.md), approved on 24 December
2026 with all six questions decided. Stages (a) and (b) are on `master`.

**How detailed:** stage (c) is planned in tasks. (d) is planned as far as (c) does not change it. (e) starts with a trial
whose result decides about (e) and (f), so these two have a gate and an outline, no tasks.

| Stage | A program can | Risk |
|---|---|---|
| (c) | use threads and locks; what crosses is copied | medium: much of the host has to become safe for several threads |
| (d) | share buffers of numbers without a copy; `Atomic` | medium: the first memory of our own |
| (e) | share everything, and run without a collector | high: the data part of the engine anew, and a mistake of our compiler can then corrupt memory |
| (f) | free circles in long scripts | low, if (e) stands |

## Decisions

| # | Decision | Reason |
|---|---|---|
| T1 | Each thread has a session of its own, with the same modules in the same order. `SharedModule` and `SharedRuntime` already load machine code once for all | A store of Isoline belongs to one thread at a time; collected objects cannot leave it |
| T2 | A copy goes through a list of plain bytes, `Parcel`, not from store to store | The two stores are never used at the same time, a queue can hold it, and it is tested without threads |
| T3 | The checker comes before the engine: `crosses`, `threads`, `shared n` and levels are checked before a thread can be started | As in stage (b): no version accepts a word without checking it |
| T4 | Threads are started by the host in a pool that stays ready. If all are busy, a thread that waits for its own runs them itself | Appendix C of the design needs it |
| T5 | Whatever a task adds runs under ThreadSanitizer in CI from its first day | A race that no test provokes is found by nobody |
| T6 | Without `threads` in its `uses` line, a program starts and runs exactly as fast as today | The shell stays the main use |

## Review focus

1. **Something that crosses although it must not:** a `ref` behind a generic type, a function with `state`, a file handle.
2. **A lock that stays taken:** after a failed check, `exit`, Ctrl-C, a trap.
3. **A value that is closed twice or never,** when it is handed over between threads.
4. **The host:** output, environment, working directory, open files, kept proofs, history.

---

## Stage (c): threads that copy

| Task | Part | Needs |
|---|---|---|
| c1 | The limit `crosses`, and "holding counts as using" | |
| c2 | The effects `threads` and `shared n`; `process` no longer hides `state` | c1 |
| c3 | `Parcel`: a value as bytes and back | |
| c4 | The host, safe for several threads | |
| c5 | A pool of sessions; `Thread.both`, `Thread.map`, `Thread.each` | c1 to c4 |
| c6 | Mistakes: failed checks, Ctrl-C, traps | c5 |
| c7 | `Lock` with levels that are written | c2, c6 |
| c8 | Owned values and handles that cross; `Thread.serve` | c5, c7 |
| c9 | The prover, documentation, examples, playground | all |

**Already there from stage (a):** the limit `crosses` for what a function keeps (`EffectScheme::kept`), "holding counts as
using", and `process` without `state`. So c1 is to use that limit at `Thread` functions and to say why something does not
cross, and c2 only adds `threads` and `shared n`.

**Built (25 December), and where it differs from the tasks below:**

- c1, c2: as planned. The rule stands in `check/RuleThreads.cpp` and `check/LockLevels.cpp`. Also what closes a value is
  looked at. Not at the prompt yet, and a function that takes the function for the thread as a parameter does not work.
- c3: `copied_out` and `copied_in` in `threads.wat`, instead of a class `Parcel` in C++. The parts of a value stand behind
  it and are read backwards, so there is no recursion. **A text or list that is used twice becomes two.** What must not
  cross has no row in the table of kinds, so it traps.
- T6, measured: with all of this in `runtime.wat`, each program took 28.60 million instructions to start instead of 24.35.
  So it stands in `threads.wat`, a module that is only loaded for programs with threads or locks: 24.93 million. The types
  that both modules use are in `types.wat`.
- c4: read through instead of a table: what is shared has a lock or never changes. The sessions of other threads never ask
  the terminal. ThreadSanitizer runs in CI.
- c5: `Threads` is the pool. Whoever waits runs calls itself. A list of more than 512 elements goes in 512 parts.
- c6: the first failure is told at once, and stops the others.
- c7: without `Lock.changeWith`, since `Lock.change` gives a result, too. The levels are compared again when it runs.
- c8: `Thread.serve`, `Server` and `Connection`. A connection crosses as a number; its socket is in a table that all threads
  share. An open file cannot cross yet, since it follows the older rules.
- c9: `Thread.map` is `map` for the prover. The playground makes the calls one after the other.

### Task c1: What may cross

**Files:** `check/{Scheme,Signatures,HeldTypes,EffectWalk*}`, one row of `TypeLimit`.

- Found from the body for private functions, written in exported ones, as `ordered` is.
- [x] Tests: every row of the design's table "What may cross"; the function `hide` of the design; all of the library in a
  table that a test holds.
  **There:** `tests/errors/effect_thread_*`, `lock_guards_a_function`, and `hide` as `effect_thread_hidden_ref`.

### Task c2: Effects

- A number at an effect, `shared 10`, the smallest level that a function takes. Joined, inferred, and written by `--fix`.
- [x] Tests: `cd` and `Env.set` in the function of a thread are errors that name `state`; levels through two functions.
  **There:** `effect_thread_environment`; `effect_lock_order` and `threads/lock_levels` for the levels.

### Task c3: `Parcel`

**Files:** new `src/runtime/Parcel.{hpp,cpp}`.

- **How:** `decode_all` in `runtime.wat` already builds values from bytes, with a stack of its own, for what the host gives.
  It gets a counterpart, `encode`, and both learn the other numbers. The type of what crosses is known at each call of a
  `Thread` function. So the module with the call has a table of all kinds of objects that this type can reach, each with
  its `$descriptor` and a function that makes one of its parts. A number in the bytes is a place in that table. All sessions
  load the same modules, so it means the same in each. A program without threads has none of this (T6).
- Every level 1 value, without recursion over its depth, and one text or list that is used twice stays one.
- [x] Tests: random values there and back; a list with 10^6 elements; each kind that must not cross is refused by the C++
  code as well, so that a mistake of the checker is an error and no broken memory.
  **There:** since counting, a value is copied in shared memory and not written as bytes: `CountedModule.copies_for_other_threads_share_nothing`
  with 3,000 random values, and `threads/deep`.

### Task c4: The host

- One table with every native function: safe as it is, behind a lock of the host, or only on the main thread. A new native
  without a row does not build.
- Output of one `println` stays in one piece.
- [x] Tests under ThreadSanitizer: eight sessions that print, read files and ask for the environment.
  **There:** `threads/system` prints, uses files, asks for the environment and runs commands, 20 rounds in each CI run.

### Task c5: Threads

- `Thread.both`, `Thread.map`, `Thread.each`; results in the order of the input. Top-level names that the function uses go
  along. `Thread.map` does not start more threads than there are processors.
- [x] Tests: the examples of the design; a thread that starts threads; 10,000 small tasks.
  **There:** `tests/docs/threads_*`, `threads/nested`, and `threads/map` with 10,000.
- [x] Measure: start of a program without threads (T6), the cost of a task, and from which size on `Thread.map` pays.
  **Measured (#300, #301):** 2 % more instructions at the start without threads, and 1 to 3 ms for the first use. 1,000 calls of 0.6 ms
  take 604 ms with `map` and 58 ms with `Thread.map`; with a million calls that do almost nothing, it is 255 and 225 ms.

### Task c6: Mistakes

- A failed check stops the others as Ctrl-C does, and values are finished. The first failure is the one that is told.
- [x] Tests: each way out of the review focus, in the first, a middle and the last thread, 1,000 times each in random order.
  **Done on 27 December:** a failed check with two locks held, 1,000 times each in the first, a middle and the last call, and
  Ctrl-C 250 times. Nothing hung. In 178 of the 3,000 failures, another thread told first that a lock was broken; now each
  tells the reason. `Program.a_failure_on_a_thread_is_told_by_its_reason` repeats it 90 times. `exit` cannot stand there.

### Task c7: Locks

- `Lock.make`, `Lock.at`, `Lock.read`, `Lock.change`, `Lock.changeWith`; the content is copied in and out. A lock whose
  change was stopped is broken, and says so to whoever asks.
- Refused while a lock is held: `threads`, `diverge`, functions whose effects are not stated, a lock that is not higher.
- [x] Tests: `sell` and `journal` of the design; the pool of connections; a random program with locks never hangs, run with
  a time limit.
  **There:** `tests/docs/threads_levels`, `threads/lock_several` with random pairs of three locks, and `Locks_test.cpp`. There is no
  pool of connections in the library.

### Task c8: Handing over

- A host handle moves to another session; the giver forgets it and does not close it.
- [x] Tests: a small web server in `examples/`, with 1,000 connections, closed exactly once each.
  **There:** `examples/web_server.endo`, and `Program.a_server_answers_on_several_threads_and_closes_each_connection`.

### Task c9: Everything once

- The prover reads `Thread.map f` as `map f`. The content of a lock is unknown at each `change`, except for the condition of
  its type, which has to hold again at the end.
- [x] Documentation `docs/language/threads.md`, a row on the page about safety, the page on trust.
  **There,** with `docs/safety.md` and `docs/language/trust.md`.
- [x] The playground says that it has no threads.
  **Differently:** it has them, and makes the calls one after the other. The page about threads says so.

**(c) is done when** the server example runs for ten minutes under ThreadSanitizer without a finding, on Linux and macOS,
and all tests pass on Windows.

- [x] Ten minutes on Linux (#300): 3,141,297 answers, none wrong, no report, and no growth of memory.
- [x] Ten minutes on macOS (27 December, `scripts/soak-web-server.py`): 947,589 answers, no number missing or twice, 105,284 clients
  that hung up in the middle, no report, and no growth of memory. One report was left out: `errno`, whose memory a new
  thread gets from one that has ended.
- [x] All tests on Windows.

---

## Stage (d): buffers in memory of our own

| Task | Part |
|---|---|
| d1 | An allocator in linear memory, written in WebAssembly, tested alone with random calls against a simple model; it is whole again after a trap at any instruction |
| d2 | `Buffer` of numbers, `bool` and bytes there. No program notices, except by its speed; other elements stay as they are |
| d3 | Shared memory, only for programs with `threads`: the library exists once with and once without sharing |
| d4 | A buffer lent to threads for reading without a copy. Handed over, it changes its owner without one |
| d5 | `Atomic` for whole numbers and `bool`, sequentially consistent |
| d6 | Files and network read into a `Buffer` of bytes and write from one, without a copy |

**Built (25 December), and where it differs:**

- d1: `memory.wat`. Each size is a power of two, so taking and giving back need no search.
- d2: `buffers.wat`. The first element decides where a buffer has its elements, so generic functions need no types.
- d3: the build makes the same modules a second time without sharing, for the playground. Everywhere else, they are shared
  also in programs without threads.
- d4: only buffers of numbers and `bool` cross. A thread cannot give one back.
- d5: `Atomic.change` with an ordinary function instead of an addition of its own, so that proofs and checks apply.
- d6: `File.read`, `File.write` and `Connection.answerBytes`. The bytes are copied once, in pieces of 64 KB: Isoline gives
  nobody the address of a shared memory. Requests have no body yet, so nothing is read from the network.
- The functions written in Endo stand in files of their own. In `Prelude.endo`, they made each program that uses one of its
  functions load the module for buffers.

- [x] Before d2, measure: `Buffer` against `list`. Today, 1,000,000 appends and reads take 234 ms with a `Buffer` and 140 ms
  with a list (endo daa2f0c6), so today's `Buffer` is no gain yet.
  **Measured (#301)**, in millions of instructions for 1,000,000 numbers: filling takes 844 and 1,361 with a list, reading 686 and 1,553.
- [x] After d4, measure: a sum over 10^8 numbers on 1, 2, 4 and 8 threads.
  **Measured on 27 December,** ten rounds over 10^8 numbers on 16 cores that were also in use: 1.98 s on one thread, 1.08 s on
  2, 0.71 s on 4 and 0.50 s on 8.

**(d) is done when** `Buffer` is faster than `list` for every operation that both have, and d4 grows with the threads.

**It is, since 27 December.** Counting had made lists much faster than when this was written, and then buffers were slower:
each `Buffer.get` made an object for its `Some`, and each `Buffer.append` a cell for the `mut`. Neither is needed any more.
In millions of instructions for 1,000,000 numbers:

| | Buffer before | Buffer now | List |
|---|---|---|---|
| Make | 41 | 41 | 2,183 |
| Fill | 1,122 | 101 | 213 |
| Read, 20 times | 16,840 | 1,172 | 2,758 |
| Make, and take out one by one | 3,028 | 107 | 2,423 |

---

## Gate: the trial for stage (e)

A trial in a branch of its own, thrown away afterwards. It has lists, texts, closures and one trap, compiled by hand-made
rules, no complete compiler. It answers:

| Question | Go on if |
|---|---|
| Speed of `map`, `filter`, texts and a tree, against today's | none is slower than 1.2 times, and at least half are faster |
| Memory for a list of 10^6 numbers | at most two thirds of today's |
| Longest stop | under 1 ms, where today's collector needs more |
| After a trap in the middle of `allocate` | the heap is whole again, in every one of 10^5 random trials |
| Size of the pass for last uses | it can be tested alone, against a simple model |

The numbers are written into this plan. **If one of them fails, (e) and (f) are not built,** everything before stays, and
#280 is closed with the reason. The owner sees the result in any case, since (e) gives up something: today a mistake of our
compiler cannot corrupt the memory of a program.

### The result (25 December 2026)

Written by hand in WebAssembly, by the rules that a compiler would follow, and run by the same engine. "Collected" is the
same code on objects like today's, since Endo's own `map` is slower for a reason that has nothing to do with counting.
Medians of nine measurements on one core of a quiet machine:

| 1,000,000 elements, ms | Endo today | Collected | Counted | Counted / collected |
|---|---|---|---|---|
| `map`, nobody else has the list | 72.8 | 49.3 | 4.0 | 0.08 |
| `map`, somebody still has it | 76.8 | 56.7 | 54.6 | 0.96 |
| `filter` | 57.8 | 43.8 | 12.0 | 0.27 |
| 300,000 texts | 14.6 | 10.4 | 11.3 | 1.09 |
| a tree with 262,143 nodes | 11.2 | 10.1 | 6.6 | 0.65 |

| Question | Limit | Result |
|---|---|---|
| Speed | none slower than 1.2 times, half faster | met: 1.09 at most, 4 of 5 faster, one of them only by 4 % |
| Memory of 10^6 numbers | two thirds | met: 24 bytes for each instead of 66 |
| Longest stop | 1 ms, where today needs more | met: 0.05 ms instead of 64 ms, with two million numbers in memory |
| Aborted in the middle of `allocate` | whole again in 10^5 trials | met: 237,820 aborts, nothing damaged |
| The pass for last uses | can be tested alone | met: 45 lines, 100,000 random programs against a model, which finds mistakes that are put in |

**What to know about it:** texts were at 1.53 at first, since `memory.copy` is slow for a few bytes; words are copied one
by one now. The pass in miniature has no loops, functions as values and tail calls. Only one thread was measured: counts
that several threads change need atomic operations. And the price stays: a mistake of our compiler can then corrupt the
memory of a program, which is impossible today.

**Afterwards**, `map` and the others no longer copy their result a second time to turn it around. `map` now takes 52 ms
instead of 73, and `filter` 45 instead of 58, which is what "collected" says above.

## Outline of (e) and (f)

Stage (e) has [a plan of its own](2026-12-26-ownership-stage-e.md).

- **(e)** Last uses and releases as a pass in front of the code generator; objects in linear memory (about 700 lines of
  `runtime.wat`, nine files of `src/codegen`, the inside of `Values`); function values as numbers in a table; a collection
  between two commands of the prompt; marks for what is shared; both engines side by side until the old one goes.
- **(f)** Trial deletion for values of `gc` types, started by making one.

## Afterwards, in any order

`Thread.scope`, computed levels with the prover, channels, limits on effects such as paths and hosts.

## The order of everything

1. The open pull requests of today (endo#297, endo#286).
2. [The proofs that are left](2026-12-25-proofs-that-are-left.md): what they add is used by `Lock` and `Buffer`.
3. Stage (c), then (d).
4. The trial, and the decision.
