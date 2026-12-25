# Ownership, stage (e): counted values in linear memory

The trial met all of its limits ([result](2026-12-25-ownership-stages-c-to-f.md#the-result-25-december-2026)), so this is
to be built. Design: [appendix E](../specs/2026-12-24-ownership-and-threads-design.md#e-what-stage-e-has-to-build).

**Goal.** Lists, texts, records, closures and all other values live in linear memory and have a count of their users. The
last user releases them. Programs behave as before, stop for less than 1 ms, and threads share values without a copy.

**The rule for the way there.** Today's engine stays the default, and every test runs on it, until the new one passes the
same tests. Each task can be merged alone. Whoever stops halfway has lost nothing but the unused code, which then goes.

## Tasks

| Task | What | Done when |
|---|---|---|
| e1 | **The pass.** For each function: where a value gets one user more, and where one ends. In front of `src/codegen`, as data beside the typed tree | the model of the trial, now also with loops, functions as values, tail calls, `break`, `?` and `let use`, finds no mistake in 10^6 random programs, and finds each mistake that is put in |
| e2 | **The heap for values.** On the allocator of `buffers.wat`: a header with count, kind and size; releasing in small steps, so that a long list does not stop the program | aborted at any instruction, the heap is whole again, as in the trial; no step frees more than a fixed number of objects |
| e3 | **A second `Representation`**, chosen by `--memory counted`: numbers, texts, tuples, records, lists, unions | the test corpus for these passes on both engines, and a build that fills freed memory finds nothing |
| e4 | **Function values** as numbers in a table, with what they captured in linear memory; `lazy`, `seq` | as e3 |
| e5 | **C++ that holds values** (`Values`): each handle gives its count back, also when a call fails | after each test, no object is left over |
| e6 | **The prompt:** constants are copied once, top-level names stay, and values in a circle are found between two commands | 10,000 commands in one session, with the same memory at the end as after 100 |
| e7 | **Threads:** counts that several threads change are atomic, others are not; nothing is copied to cross | ThreadSanitizer is silent; the speed of one thread does not change |
| e8 | **The switch:** counted is the default. Both engines run the whole corpus and the random programs, and give the same | all of CI green; the table of the trial, measured with real programs, still meets its limits |
| e9 | **Today's engine goes**, after a while in which nothing was found | one engine, less code than with two |

## What would stop it

Checked after e3, with real compiled programs in place of those written by hand:

- a program of the table is slower than 1.2 times what it is today, and nobody finds out why;
- the build that fills freed memory still finds mistakes that the model did not know. Then the model is too simple, and is
  mended first.

If so: it is written down here and in #280, today's engine stays, and e4 to e9 are not built.

## Open, with a proposal

1. **A mistake of the compiler can corrupt the memory of a program**, which is impossible today. It cannot leave
   WebAssembly's memory, so the system around it stays safe. Proposal: a debug build and nightly tests that fill freed
   memory, for good and not only until e8.
2. **Values in a circle** can only come from a `ref` or a `lazy`. Until stage (f), a script that makes many of them needs
   more memory until it ends; the prompt finds them in e6. Proposal: `endo check` names the types that can do it.
3. **4 GiB** for a program with all of its threads, since addresses have 4 bytes. Proposal: accept it, and say it in the
   docs.
