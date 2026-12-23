# Isoline trial: results

Date: 2026-12-22 · Plan: `docs/superpowers/plans/2026-12-22-isoline-build-and-trial.md`

**The design stands.** Endo's values become Isoline's garbage-collected objects. Memory in very long sessions is at our limit
and needs an improvement in Isoline (contour-terminal/isoline#477).

Isoline `16bb7f7c`, Release build with Clang 23, one Apple arm64 Mac. Other work was running the whole time (load average 7 to 86), so
repeated work was timed by CPU time, not elapsed time. The program is on the local branch `trial/isoline-values`, last commit `debc84d7`; it
is not merged.

## Answers

| Question | The design stands if | Result | |
|---|---|---|---|
| Are generic lists fast enough? | compiled code no slower than CoreVM | sum 23 to 34 ns per element through a function object, CoreVM 68; map 75 to 78 ns, CoreVM 216 to 226 | met |
| Is the Ctrl-C check cheap? | at most 1 ns per iteration, compiled | 0.18 ns in an empty loop, 0.82 ns in a loop with a call | met |
| Is a prompt command quick? | median below 5 ms, 90th percentile below 10 ms | compiled 0.16 and up to 0.48 ms; after a pause 0.94 and 1.07 ms | met |
| Can a shell stay open? | 10,000 commands add less than 256 MB | compiled 268 MB (255.8 MiB), interpreter 90 MB | at the limit |
| How should strings cross? | shows what bulk access gains | reading 16 bytes: about 155 ns through linear memory, about 11 ns estimated in bulk | bulk access is worth adding |
| Which engine at the prompt? | the one with the shorter median | the interpreter starts faster (0.015 ms) | compiled all the same, see below |
| Does cleanup run on every kind of stop? | all checks pass | 34 of 34 on both engines | met |

**Why compiled at the prompt:** a store has one engine, so an interpreted prompt would also interpret the user's functions and the library,
which run several times slower that way. A compiled command starts in a fraction of what anyone notices.

## What it means for Endo

- **Numbers in lists stay boxed.** Adding up boxed numbers takes 3.7 ns each, unboxed 2.5, with 31-bit references 2.9. Not worth a second form.
- **Building lists costs mostly collection.** With 1,000,000 elements, about three quarters of the time of `map`; with 1,000 elements it
  takes 20 ns each. A full collection takes 3.6 ms with 100,000 live boxed cells and 36 ms with 1,000,000. Shells that hold much data pay more.
- **The interpreter is slower than CoreVM** on such lists, by 20 to 60 %. It is used only where Isoline cannot compile.
- **Loading the library must use precompiled code.** Compiling 500 functions takes 24 ms, loading them precompiled 1.3 ms. Endo may not
  keep such code on disk while Isoline's identity leaves out core-cpp (see `cmake/EndoThirdParties.cmake`); that has to be solved with the library.
- **`maxInstances` must be raised;** the default store refused a command after 9,998.

## Rules for stopping, for the code generator

Shown by the program, in part found by its reviews:

1. The countdown is a global of the runtime module, cached in a local during a loop. It is written back before a call, a `throw` and every way out of
   the loop, and loaded again after a call, also in a handler inside the loop that catches a callee's exception.
2. The host answers the question for Ctrl-C with: go on, cancel, abandon the cleanup, or go on and stop after the cleanup.
3. Every cleanup raises the count of running cleanups, also when it is compiled inline.
4. When a program is stopped, the cleanup asks once right at its start and ignores a press seen then: it belongs to the one that stopped the program.
   The trial asked only after 1,024 iterations, which can drop presses made long after the cleanup began.
5. An error value returned by a cleanup is printed. A failed check in a cleanup never replaces what is under way.
6. After a trap the host resets the runtime module's state.

## Limits of these numbers

- **Not measured:** x86-64, Linux, Windows, pages of 4 KiB, real programs, real Ctrl-C signals, the check at the entry of recursive functions.
- **CoreVM's side:** it inlines the function given to `fold` and `map`, so it does less work than Isoline does here; "faster" holds all the more, but 68 ns
  is not what a call costs it. It was timed in fresh processes and with its trace hook, which today's Endo has too. Without that hook it would be faster by
  an unknown amount.
- **The estimate for strings** covers reading only. Creating a string also pays for allocation and collection.
- **"90th percentile" of repeated work** is the slowest of seven averages.
- 256 MB in decimal units are reached at about 9,500 compiled commands, before any limit of Isoline's store.

## Found on the way

`endo` turned every VM instruction into text for a log that was off, which made programs about 200 times slower. Fixed in contour-terminal/endo#210.
