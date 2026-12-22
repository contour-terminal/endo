# Isoline as Endo's runtime

Status: approved · 2026-12-22

Items marked **(call)** were filled in by the author of this document rather than decided by the
project owner. Statements about Isoline come from its documentation and headers at `da31254e`; nothing
has been measured yet unless it says so. The trial of step 3 has since been done: see
[its results](2026-12-22-isoline-trial-results.md).

Companion of [the strict language design](2026-12-22-strict-verified-language-design.md) ("the language
design"), which defines the language, the typed tree and the stages. This document is its stage 2 and
the port's share of stage 4.

## Intent

Endo programs are to run on [Isoline](https://github.com/contour-terminal/isoline), the WebAssembly
runtime of the Contour Terminal projects, instead of on CoreVM. CoreVM is replaced completely, not kept
as a second engine.

Why: WebAssembly gives a sandboxed target that is specified and tested independently of Endo, with
native compilation on x86-64 and arm64. It also serves verification, which the language design makes the
central promise: the less hand-written runtime there is between a proof and the machine, the less has to
be trusted.

## Goals

- Everything the language design lets a user run, runs on Isoline: files, the prompt, completers,
  prompt functions and callbacks.
- The code generator reads only the typed tree and the built-in catalogue.
- Every proof mark not listed as proven becomes a runtime check, and a failure names its mark and source
  location.
- `let use` and `finally` run after a failed check, `exit` and Ctrl-C.
- After the switch, `src/CoreVM/`, today's code generator and the Binaryen backend are gone.

## Non-goals

- Running today's language on Isoline. No code is generated from today's syntax tree or CoreVM's IR.
- Shipping a release that contains both engines in use, or an option to choose one.
- Standalone native executables from Endo programs. Isoline plans them (isoline#19); a later project.
- WebAssembly components, or running third-party WebAssembly from Endo.

## Anti-goals

- **No workarounds for Isoline.** A missing feature or defect is fixed there and the pin is moved, as
  with core-cpp.
- **No CoreVM in disguise.** Values do not live in C++ with programs holding handles to them.
- **No silent divergence** between what the verifier assumes about an operation and what the generated
  code does.

## Decided by the project owner

- Isoline replaces CoreVM completely.
- Isoline is pinned to a commit of its master branch, never to the name `master`, until it has a
  release.
- CoreVM goes when Isoline is introduced; the moment was left to the port. **The port's choice: the
  switch to the strict language** (stage 4 of the language design). Until then, Isoline is built and
  tested but runs no user programs. Deleting CoreVM is part of the switch, not a follow-up.
- Values are Isoline's garbage-collected objects, and fast access to strings is added to Isoline.
- core-cpp is updated first, in a pull request of its own.
- The website's playground is rebuilt as part of this project, without holding up the switch.
- `endo -o file.wasm` is removed at the switch and comes back later (contour-terminal/endo#206).
- The debugger is rebuilt as part of this project, on isoline#17 if it is ready, without holding up the switch
  (contour-terminal/endo#207).

## Approaches

**Where values live**

- **A. WebAssembly GC objects.** Isoline reclaims memory, and generated code is typed. The host can read
  arrays only one element at a time today, so Isoline needs bulk access.
- **B. Linear memory with our own memory manager.** The host reads strings directly, but Endo would
  need a garbage collector of its own again, including finding references on the stack.
- **C. Values in C++, programs hold handles.** Most built-ins could stay. Nearly every operation becomes
  a call into the host, and nothing tells the host when a value is no longer used.

**Picked: A.**

**When CoreVM goes**

- **At the switch.** Nothing is ported twice, and the existing tests keep a working baseline until they
  are converted. CoreVM stays in the repository longer.
- **Earlier**, by porting today's language first. CoreVM goes sooner, at the price of a code generator
  that verification then replaces.

**Picked: at the switch.**

**How generic code sees values**

- **Boxes that describe themselves (picked).** In a generic position every value is one reference, and a
  number is a small object that knows its type. Printing and comparing need no extra information. Numbers
  in lists cost an allocation.
- **Specialising** each generic function per type. Fastest code, but prompt commands are compiled one at a
  time, so lists crossing from one to the next would still need one common form.
- **Hidden type arguments** passed at run time. No boxes for printing, but every generic call gets
  slower and the tree would have to carry them everywhere.

Specialising can be added later as an optimisation without changing the form values have between
modules. **(call: the whole choice)**

**What the runtime library is written in**

- **Endo itself where possible (picked).** List and string functions such as `map`, `filter` and
  `length` are ordinary Endo code. Their contracts can then be *proven*, where the language design otherwise
  has to trust the solver's description of a built-in.
- **WebAssembly text** for the few operations Endo cannot express, such as concatenating bytes. Isoline
  has the assembler (`isoline::text`).
- **C++** for everything that touches the system, through host functions.

A function moves to a lower row only for a reason stated next to it. **(call: the whole choice)**

The Endo source of such a function is its only definition: the catalogue entry, its contract included, comes
from that source, and the solver uses it like any other function. It is compiled when Endo is built, and the
result is embedded, so that starting a shell compiles nothing. **(call, agreed with the language session)**

**Which engine**

- **Compiled where Isoline has a code generator (x86-64, arm64), its fast interpreter elsewhere (picked).**
  Tests run on both. On macOS a signed build needs the `allow-jit` entitlement.
- **Interpreter only.** Simpler to ship, slower for real programs.

The trial compared both for short prompt commands: a compiled one starts in about 0.16 ms, so the prompt uses compiled code
too. **(call: the whole choice)**

## Architecture

```
typed tree ──► code generator ──► Isoline module ──► engine ──► store
                    ▲                                             ▲
             built-in catalogue ─────────────► host functions ────┘
```

New components, all free of CoreVM types: **(call: names and split)**

| Directory | Purpose |
|---|---|
| `src/codegen/` | Typed tree to an `isoline::binary::Module`, encoded with Isoline's encoder. Knows nothing about processes, files or the shell. |
| `src/runtime/` | Owns engine and store; loads, links and calls modules; converts values between C++ and Endo; reports failures. |
| `src/runtime/library/` | The runtime library: Endo and WebAssembly text sources. |
| `src/runtime/host/` | Host functions for the built-in catalogue, over the interfaces that exist today (`FileSystem`, `ProcessManager`, `HttpClient`, `TTY`, …), injected through constructors. |

Host functions are registered from a table that is checked against the catalogue: a catalogue entry
without an implementation, or the reverse, fails a test.

## Values

| Endo | Alone, type known | In a generic position |
|---|---|---|
| `i8`…`i32`, `u8`…`u32`, `bool` | `i32` | box |
| `i64`, `u64` | `i64` | box |
| `f32`, `f64` | `f32`, `f64` | box |
| `unit` | nothing | a shared constant |
| `str` | byte array, UTF-8 | same |
| `bigint` | struct: sign and array of digits | same |
| list | cell: head (generic), tail; empty is a constant | same |
| tuple, record, union case | struct: descriptor, then fields | same |
| `option`, `result` | as any union | same |
| function | struct: number of parameters, code, then captured values | same |
| `ref` | struct with one mutable field | same |
| `lazy`, `seq` | struct holding a function and, once computed, its value | same |

- **Descriptors.** Every struct starts with a reference to a descriptor: type name, case name, field
  names. Formatting, `==` and error messages use it. The descriptor also keeps apart types that look the
  same to WebAssembly, which compares types by structure. **(call)**
- **Boxes** are one struct type per number type, declared in one fixed group so that they stay distinct. The trial
  found them cheap enough to do without a second form for small numbers.
- **Strings are immutable** and hold valid UTF-8. A substring is a copy. **(call)**
- **Refinements are erased.** A `Port` is an `i64`. Value parameters do not exist at run time.
- **Shared types.** Every module declares the same fixed group of runtime types; Isoline makes equal
  groups one type across all modules of a store.
- **What crosses to C++** is numbers, strings and opaque handles, nothing else. Isoline lets the host create
  only simple stand-alone types, not list cells, records or boxes. A built-in that returns a list or a record
  therefore returns its parts packed into a byte string, and a wrapper in the runtime library builds the value;
  arguments go the other way. Strings are a stand-alone array type, so the host can create them. **(call)**
- Handles are valid for the duration of a call. The host holds on to one explicitly where a value outlives it,
  such as a registered callback.

## Functions

- A function whose callee is known is called directly, with typed parameters. Functions used as values also
  get an entry with one generic signature per number of parameters. **(call)**
- A call through a function value compares the number of arguments with the number the function takes. If they
  are equal, which is the usual case, it calls directly. Otherwise a routine in the runtime library makes a partial
  application, or calls and applies the rest to the result. The number a function takes is that of its definition,
  never derived from its type: `let counter () = (let r = ref 0 in fun () -> …)` takes one argument, and
  calling it creates the `ref` right away, once. **(call)**
- Tail calls named by the tree become WebAssembly tail calls. WebAssembly requires caller and callee to have
  the same result type, which a call through a function value breaks if the result is an unboxed number. A
  function that makes such a tail call returns its result boxed, as does every function that tail-calls it. An exported
  function can be called in both forms. **(call)**
- Partial application allocates a function object holding the arguments so far.

## When a program stops

| Cause | Mechanism | Cleanup runs |
|---|---|---|
| Failed check, `unreachable` | exception `failure` with the mark's module and number | yes |
| `exit` | exception `exit` with the code | yes |
| Ctrl-C | exception `cancelled` | yes |
| Error handled by `try … with` | jump within the function | yes |
| Ctrl-C repeated during cleanup | trap | no |
| Memory or stack exhausted | trap | no |

- `try … with` only handles errors that leave its own body through `?` or a failing command, never one from inside a
  called function, so it needs no exception. It cannot see the three exceptions above. Cleanup catches them and
  throws them on.
- An error raised *by* cleanup never replaces a `failure`, `exit` or `cancelled` that is under way; it is
  printed instead. Otherwise `try … with` could swallow a failed check. **(call)**
- **Ctrl-C.** Signals reach Endo only when it asks for them (`InterruptThrottle`). Generated code therefore counts
  down at every loop iteration, at the entry of recursive functions and whenever a function value is called, and at zero calls
  a cheap host function that asks. The countdown is a global that loops cache in a local. The exact rules are in the
  [trial's results](2026-12-22-isoline-trial-results.md). Loops in the runtime library do the same. A host function that waits, for example for a process, also
  ends early. Isoline's own interrupt is not used, because it is final for a store. **(call: the mechanism)**
- **Ctrl-C during cleanup** first prints that cleanup is running and that another Ctrl-C will abandon it. That next
  one ends the program with a trap. The session and its definitions survive in every case. A quick double press
  before cleanup has started counts once. If the body had ended normally, the program ends as cancelled after its cleanup.
  **(call)**
- Each call from the host goes through an entry that catches everything and returns an outcome, so the host has one
  way of learning how a call ended. When a host function calls back into a program, it passes such an outcome on.
- After a trap, files and processes the program still held are closed by the runtime, which keeps a list of
  them, and the state of the runtime module is reset. The session stays usable.

## Prompt sessions

- One store per shell session. Each prompt command is compiled to a module of its own and linked against
  the definitions of earlier ones.
- A definition that outlives its command is an exported global or function. Defining a name again affects later
  commands; functions already compiled keep the old one. **(call, to be agreed with the language design's
  interface document)**
- Scripts run in a store of their own, so that they cannot leave anything behind in the session.
  **(call)**
- **Modules are never unloaded.** Isoline keeps every instance until its store ends, and allows 10,000 by
  default. A shell that stays open for weeks would reach that, so the limit is raised. A compiled command costs about 27 KB on
  a system with pages of 16 KiB; contour-terminal/isoline#477 asks for less, to be solved before the switch.
- **Threads.** One store is used by one thread at a time. Callbacks, such as the handler of an HTTP
  server, run on the thread that owns the store. Isoline allows 100 nested calls between host and program by
  default; `map`, `filter` and the like are Endo code and do not nest.
- **Memory.** Isoline's collector limits a store to just under 2 GiB of live data. The default of 512 MiB is kept
  until something needs more. **(call)**

## Changes in Isoline

Each is a pull request there, with tests, before Endo depends on it:

1. Copy bytes between a host buffer and a byte array in one call, both ways, and create an array from a buffer.
2. For the playground: a library with the module model and the encoder but without the engines, which builds with
   Emscripten. Today the encoder is part of the library that holds the engines.
3. Only if measurements ask for it: unloading instances.

## Building

- Isoline is added with CPM next to core-cpp, pinned by commit. The first pin is
  `16bb7f7cf020a1ef69390a2f5303b68d36752a7f`. Moving the pin is a commit of its own.
- Isoline uses the parent project's core-cpp when there is one, so Endo and Isoline share a copy. Endo's
  pin must be at least the version in Isoline's `vendor/core-cpp`.
- Only the libraries Endo links are built: the core and the text assembler. No tests, command line, WASI or
  components. **(call)**
- Supported platforms and compilers have to be a subset of Isoline's. To be confirmed on Endo's CI before
  anything else is built on it.
- Binaryen is no longer needed after the switch.

## What users lose or see changed at the switch

- **Debugger.** Today's is written against CoreVM's instruction pointer, stack and trace callback, and goes with it.
  The replacement is part of this project (contour-terminal/endo#207):
  - Endo keeps a debug adapter of its own, built on the debugging interface that isoline#17 is adding (`isoline::debug`).
    That covers breakpoints, stepping, pause, call stack, locals and calling functions while stopped.
  - A debug session runs on Isoline's fast interpreter, whatever engine Endo uses otherwise.
  - The interface knows functions and byte offsets, not files or lines. The code generator therefore records the source
    position of each instruction, by function and instruction index, and the names of locals from the start. Isoline
    turns the index into an offset once the module is loaded.
  - If isoline#17 is not usable when this work starts, the code generator produces debug versions of programs
    instead, which call the debugger before each source line.
  - Like the playground, it should be ready at the switch but does not hold it up.
- **Playground.** It runs CoreVM compiled for the browser, where Isoline does not run. The replacement is part of this
  project: the checker and code generator run in the browser, and the module they produce runs in the browser's own
  engine. That needs change 2 above, host functions in JavaScript, and a way to pass strings, since JavaScript cannot
  read WebAssembly's arrays. Work starts once the code generator exists, with a check that current browsers support
  the WebAssembly features used. The aim is to have it ready at the switch. If it is late, the page shows a notice
  until it is done; the switch does not wait for it.
- **`endo -o file.wasm`.** Today's output is a standalone WASI Preview 1 module; Isoline supports only WASI 0.3.
  The option is removed at the switch and returns as a project of its own, contour-terminal/endo#206.
- **Editor support** (`src/lsp/`) uses CoreVM types only for diagnostics and types; it moves to the checker's,
  which the language design covers.

## Testing

- **Code generator:** hand-written typed trees in text form, compared by what they print. These work before the
  checker exists.
- **Whole programs:** a new endo-test mode that runs strict files on Isoline. Plan 1.1 of the language design
  delivers the first converted tests.
- **Garbage collection:** a test build collects at every call into the host and checks that no handle is left behind.
  Isoline tests the collector itself. **(call)**
- **Checks:** every kind of proof mark has a test in which it fails, checking message, location, cleanup, and that
  the shell lives on.
- **Runtime library:** functions written in Endo go through `endo check` once verification exists.
- **Speed:** a small set of programs, timed against CoreVM. The bar for the switch: no program noticeably slower,
  and a trivial prompt command without a delay one can feel, taken as 20 ms from Enter to result. **(call)**

## Steps

Each is planned and merged on its own. Steps 1 to 4 do not need the typed tree.

1. **core-cpp 0.27** (contour-terminal/endo#205). Done.
2. **Isoline in the build**, with one test that runs a trivial module, on every platform CI covers. Records
   the cost in build time and binary size.
3. **Trial**, kept out of the product: strings, lists, boxes, functions, exceptions with cleanup, and Ctrl-C,
   written in WebAssembly text. Measures host access to strings, boxing, the cost of the Ctrl-C check, the time from
   text to running for a small module, and memory per prompt command. **If garbage-collected objects turn out
   unsuitable, this document is revised before anything is built on them.**
4. **Bulk access in Isoline**, then the value layer and `src/runtime/`.
5. **Code generator** for plan 1.1's tree: everything but commands and contracts.
6. **Commands, effects and the host functions** of the catalogue, with plan 1.2.
7. **Checked contracts and `bigint` clauses**, with plan 1.3.
8. **Sessions**: several modules in one store, definitions that outlive a command, callbacks. Tested with
   hand-written trees and strict files, since the prompt's front end does not exist yet.
9. **Playground and debugger.** Can run alongside steps 6 to 8. Prompt input arrives only with the switch.
10. **The switch**, together with the language design's stage 4. That stage provides the prompt's front end and its
   nodes in the tree; the port generates code for them and connects prompt, completers and prompt functions.

### Ready for the switch when

- every converted test passes on Isoline, on all supported platforms;
- every catalogue entry is implemented;
- the speed bar is met, and a session of 10,000 trivial commands uses less than 256 MB more than a
  fresh one **(call: the number, revised after the trial)**;
- cleanup and Ctrl-C behave as described above.

The switch removes `src/CoreVM/`, `src/endo-language/codegen/`, `CompileToIR.*`, `CompileToWasm.*`,
`wasm_bridge.cpp`, `src/dap/`, the Binaryen lookup, and the documentation of all of them, in the same pull request or in a
series merged without a release in between.

## Working with the language design

- Both sessions agree on the typed tree's interface document before it is merged, and on every later change to
  the tree or the catalogue.
- The port needs from the tree what "The typed tree" lists. Because boxes describe themselves, it needs no type
  arguments at run time beyond those listed at each call.
- Agreed with that session, to be written into the interface document:
  - Built-ins that work for several number types, such as `checkedSum`, name the type at each call. User functions
    cannot be generic over number types.
  - Mark numbers are unique per file. Compiled functions keep the old definition when a prompt name is defined again.
  - Library functions written in Endo have one source, which is also their catalogue entry. The language session
    owns signatures, contracts and a simple recursive definition that the solver can use. The port owns faster
    versions, whose `ensures` says that they equal the simple one, and the WebAssembly text and host functions. Until
    verification exists, none of these contracts is presented as proven.
- Generated code never drops a call that builds a list or string, even if the result is unused, because proofs rely
  on such values having existed.
- `src/CoreVM/` and today's code generator are changed only to delete them.

## Left to the builder

- The code generator's internal structure, and whether it needs a small intermediate form.
- The exact layout of descriptors and the runtime type group.
- Which library functions start in WebAssembly text.
- How compiled scripts are cached, if at all.
