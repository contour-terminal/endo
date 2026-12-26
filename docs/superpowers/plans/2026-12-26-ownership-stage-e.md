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

## State (26 December 2026)

- **e1 is done**, but for functions inside of a function that use each other. 10^6 random programs count right, and all
  functions of the library and of the test corpus are supported.
- **e2 is done:** `heap.wat`. A program can be aborted at each of its calls inside of the heap, which stays whole.

## How e3 is built

**Generic code is told what its values are.** Today, a number in a list is an object of its own that says so, which is why
a list takes 66 bytes for each element. The trial did without, since its code was written for one type. So a function
with type parameters gets one more argument for each of them: a description of the type. With it, the function knows
whether a value has users to count, and how to compare it and make a text of it. A function value keeps the
descriptions that it needs, as it keeps its captures.

| 1,000,000 elements, one core, ms | Type known | Description passed | |
|---|---|---|---|
| `map`, nobody else has the list | 7.1 | 7.4 | 1.05 |
| `filter` | 12.8 | 13.0 | 1.01 |

Measured while other work ran on the machine, so only the ratio counts. For a list that somebody else has, too, the
times varied too much to say anything.

Two other ways, and why not: a copy of each function for each type makes programs larger, and the library could not be
compiled ahead of time. Keeping the objects for numbers gives up most of what the trial has shown.

**A value takes 8 bytes wherever its type is not known**, and has its own size elsewhere: a number as it is, an object as
its address.

How the descriptions get there:

- **A type without variables** has one description for each module. It is made at the first use and kept in a global, as
  the literals of texts are.
- **A type with variables in it**, such as `list<'a>` inside of a generic function, is known only while the program runs.
  `counted.wat` makes its description from those of its parts, and keeps it, so that the same parts give the same
  description again. There are few of them, as the source has few types.
- **The kind in a description** says whether its values have users to count. `keep` and `release` of a value of type `'a`
  ask it, and so does the mask of an object that has such a value in a slot.
- **Every function value** takes and gives 8 bytes for each value, whether its types are known or not. So the same one fits
  `i64 -> str` and `'a -> 'b`, and nothing has to convert in between.

| Step | What | Done when |
|---|---|---|
| e3.1 | Descriptions of types, and what `==`, `compare` and texts do with them | the same results as today's engine for random values of random types |
| e3.2 | Functions, numbers, `if`, loops, tuples and lists, for programs that need nothing else. Others are refused with the reason | `map`, `filter` and `tree` of the trial, written in Endo, run on both engines |
| e3.3 | Texts, options, results, records and unions; the library | the test corpus for these, on both engines |
| e3.4 | The table of the trial again, with these compiled programs | the limits still hold, or it stops here |

### Measured with compiled programs, 26 December

The same program and the same library (`Prelude.endo`), compiled for both kinds of memory. One free core, the middle of three
runs, in ms. "Own" are programs that bring their functions with them.

| | Today | Counted | |
|---|---|---|---|
| `map`, 1,000,000 numbers | 51.9 | 25.7 | 0.50 |
| `filter` | 46.2 | 23.6 | 0.51 |
| `sort`, 100,000 numbers | 172.9 | 122.0 | 0.70 |
| `groupBy`, 20,000 texts in 20 groups | 33.7 | 34.3 | 1.01 |
| own: 300,000 texts | 53.8 | 27.8 | 0.52 |
| own: a tree of 131,071 nodes | 4.8 | 3.4 | 0.71 |

No program is slower than 1.2 times what it is today. Not measured yet, as it does not compile yet: sequences, threads, and
programs that change top-level values. A cell of a list is not used again in place yet, except by `turned`.

**Buffers and threads**, measured on a busy machine: adding up 2,000,000 numbers takes 0.24 s and 49 MB with a `Buffer`,
and 0.37 s and 156 MB with a list. 100,000,000 rounds of a loop, spread with `Thread.map`, take 0.92 s on one thread,
0.50 s on two, 0.29 s on four and 0.21 s on eight.

### Islands

What the host and the runtime do is not written again. Such an expression is an **island**: its operands are computed with
counted values and copied into collected ones, the code of today does its work, and the result is copied back. That is
right for every expression that computes something from its operands. It is slow for large values, so what matters gets
rules of its own. A value whose type is not known crosses by functions that its description names. A function value gets
into the runtime inside of one of today, and only where a table says that this is safe.

`endo-test` runs the test collection this way, the prompt and threads included, and `endo-test --collected` with today's
memory. What is still refused is rare, such as a type with more than 254 cases: a script that has one is compiled for
today's memory, until e9.

The switch had two steps: **scripts first, then the prompt**, whose values all live in one kind of memory, so no single
line can fall back. `--memory=collected` gives both today's memory. The debugger reads values out of today's memory and
stays there until e9.

Scripts have switched. Real programs, whole runs in ms, the fastest of 5 on one core:

| Program | collected | counted | factor | memory in MB |
|---|---|---|---|---|
| 200,000 records, `map` and `filter` | 200 | 72 | 0.36 | 122, now 77 |
| search tree with 200,000 inserts | 250 | 130 | 0.52 | 36, now 24 |
| 1,000 functions in a list, called 1,000 times each | 26 | 19 | 0.71 | the same |
| a `seq` of 1,000,000 numbers | 22 | 20 | 0.91 | the same |
| 200,000 texts, sorted | 867 | 807 | 0.93 | 92, now 44 |
| `fib 38` | 208 | 207 | 0.99 | the same |
| 300,000 texts, split and joined | 663 | 729 | 1.10 | the same |
| one line of output | 5.4 | 6.1 | 1.12 | the same |

Counting is worse than a collector where many objects are made and dropped at once. 2,000,000 records, each with a list
of 8 numbers that nobody uses, take 0.48 s in place of 0.33 s.

A line typed at the prompt takes up to 1.4 ms longer, as more code is compiled for it: 1.73 s in place of 1.55 s for
1,000 lines, and 11.4 s in place of 7.3 s for 4,000. Starting takes as long as before.

What is refused: a type with more than 254 cases, and a function value with more than 12 arguments. A script then runs
with today's memory; the prompt says so.

### The debugger

It runs programs with counted values, too, and those that cannot count them with today's memory. For that it has:

1. **A build in which each value lives until its name ends** (`ValueEnd::WithItsName`), as whoever has stopped in a block
   wants to see its variables. Tail calls stay tail calls: they release everything right before the jump. With this mode
   for all code, the library included, the test collection and 2,000 random programs gave the same results.
2. **A reader for values in linear memory** (`CountedReader`), which goes by the types in the debug tables. For a value
   of a type variable, the program itself makes a copy that the reader of collected values understands, by the function
   that the description of the type names.
3. **Expressions** take over their arguments, so the debugger gives each of those another user first, and ends the result
   when the program goes on. If the result has a type that only the program knows, it is never freed.

The tests of the debugger run with both kinds of memory and expect the same.

### What the old engine is still for (e9)

It goes in this order, once the nightly random programs have found nothing for a while:

- **Two kinds of programs still need collected values**, found by a program for each place where the code generator
  refuses something. For the other places, the checker refuses the program first, or no program was found that gets
  there:
  - a type with more than 255 cases: the number of a case without values has to be below the first address, 256;
  - a type that has itself inside with other arguments, such as `More of 'a * N<list<'a>>`. Its description has no end.

  Proposed, and to be decided by the owner: `endo check` refuses both with a reason. For the first one, each object
  would need more room for the number of its case. For the second one, descriptions would have to be made piece by piece
  while the program runs, and all that reads them would have to know.
- **The playground** compiles for collected values. The parts of the runtime for a browser are assembled without shared
  memory already (`--unshared`), so the code generator needs the same switch for the memory that it imports. Then
  `run.mjs` starts heap.wat, counted.wat and the two others, and does the work of threads on its only one. Chrome 159
  makes shared memory on a page without special headers, too, but other browsers were not tried.
- **`--memory=collected` and the second copy of the library** go then, and with them the tests that run twice.
- **The runtime itself stays on collected values for longer:** printing, commands, files and all else in runtime.wat and
  in C++ get copies, see "Islands". Those cost time only at the border, and no program keeps them. Moving it is a
  project of its own, and only worth it if a measurement shows that the copies matter.

### Values in a circle (f)

Every circle leads through a `ref`, as nothing else changes. When a `ref` is made whose value could lead to another
one, the heap puts it into a list; any other object costs nothing more. With twice as many objects or such cells as
last time, and 8,192 at least, it looks at all that these cells reach, and takes the users among these objects off their
counts. What has none left is only reached by itself: its cells are emptied, and counting frees the rest.

So a program without such a `ref` never stops for it. One that has some stops for as long as it takes to go over what they
reach. 1,000,000 circles of two records need 22 MB, with 0.80 s in place of 0.46 s.

The tests look for circles after every 32 objects, with random graphs against a model, and with random programs.

### The prompt

A line exports a function for each of its counted values that lets go of what the value holds. In one session, as many
values are left after 10,000 lines as after 1,000. Two things are open: a function that the prompt keeps, such as
`Prompt.indicator`, is only freed at the end when it is replaced, and values in a circle are not found yet.

### Threads, in two steps

All threads share the linear memory, but each has a heap of its own: lists of free objects that no other thread touches.

1. **A value that crosses is copied once, in that memory.** The other thread gets the address and owns the copy. It can
   free it into its own lists, since all pieces come from the same allocator. So no count has to be atomic, and one thread
   is as fast as before. Today a value is copied twice: into bytes, and out of them. A buffer that is lent crosses as its
   address, without a copy.
2. **Then, sharing without a copy**, as the table above says, only if a measurement shows that the copy matters. It needs
   atomic counts for what several threads use.

Step 1 is built. For the host, such a value is a number, so starting, waiting, stopping and the order of locks are the code
of today. What a lock guards is such a copy, too. `Lock.read` copies it once more, as something of it can still be in use
when another thread has the lock. If a call on a thread fails, the copies for it stay until the program ends.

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

### What it gives, looked at on 26 December

The executable hardly gets smaller: the precompiled library for collected values is well below 1 MB of 61 MB. What it
gives is one way less to maintain and to test.

- **Goes at once:** `--memory`, the second library with its build step, the way back to collected values in
  `program::compile`, in the playground and in the prompt, and `endo-test --collected`.
- **Goes after that:** the rules of the code generator that LoweringCounted.cpp replaces. It still calls those for some
  ten kinds of nodes, such as blocks, assignments and `if`. So these become the only ones, one group after the other.
- **Stays:** runtime.wat and the engine's garbage collector. Texts, numbers without a limit and what the host gives are
  still collected values on their way into and out of a program (Crossing.cpp).
- **Is lost:** the comparison of both kinds, by which the random programs find mistakes every night. They need something
  else to be compared with before, such as an interpreter of the typed tree, or the results of the last release.
