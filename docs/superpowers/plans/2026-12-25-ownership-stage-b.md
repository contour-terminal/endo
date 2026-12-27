# Ownership, Stage (b): Owners and Lending (the Borrow Checker) Implementation Plan

> **For agentic workers:** do one task after the other, each with tests first. Steps use checkboxes.

**Goal:** `own`, `mut`, `closed by` and `Buffer` on today's collected objects, checked when compiling: no use after a
value is finished or handed over, no change behind somebody's back.

**Design:** [ownership and threads](../specs/2026-12-24-ownership-and-threads-design.md), "Level 2", approved on
24 December 2026. Tickets: endo#280 (b), and endo#279, whose proven-only default waits for this. Needs stage (a).

**Architecture:** one new analysis, `Lending`, on the typed source, beside `Ownership`. It keeps a state for each owned
or lent name along each path, as `OwnedPaths` does for one value today. The lowering needs little that is new: the end
of an owner is the cleanup of `let use`, and lending for a change is a value in and a value out. So the typed tree and
the engine learn nothing about ownership, and a program that passes the checker runs as before.

## Decisions

| # | Decision | Reason |
|---|---|---|
| B1 | **How a parameter takes its value is part of the function type:** `enum class Passing : uint8_t { Look, Change, Take }` in the checker's types. Two function types with different modes are different types | A function given as a value must not lose the word |
| B2 | It is **not** in the typed tree. The lowering replaces it: `Take` is a plain argument, `Change` a `ref` that only this call has. The caller puts the value in and takes the new one out when the call has returned | No new version of the tree. A pair of result and value was the first idea, but `mut T -> 'a` would then have another shape if `'a` stands for a function |
| B3 | The checker looks at one function at a time, and at calls only through signatures | Time grows with the size of the program; the message is always about one function |
| B4 | A state per **path** (`c`, `c.pending`, `rows[i]`), not per name. Two elements of one list overlap always | The design: two fields can be lent at once, two elements cannot |
| B5 | States: `Here`, `LentToLook(n)`, `LentToChange`, `Gone`. Where ways meet, `Gone` wins, and the value is finished on the ways where it was still there | "A value that is handed over on some ways only is finished on the others" |
| B6 | `let manual` stays readable for one release as an error with a fix that removes the word | It is in few programs; the fix is mechanical |
| B7 | `Buffer` is an engine array behind a handle in this stage. Its operations are functions of the library with `mut` parameters | Linear memory comes in stage (d), and no program must notice |
| B8 | Each refused program of the design becomes a test in `tests/errors/`, each accepted one runs in `tests/` | "Its rules are argued here, not proven" |

## Review focus

1. **A loan that outlives its call:** through a partial application, `>>`, a `lazy`, a `seq`, a record, a type variable.
2. **Two loans of the same thing under two names:** a top-level name and a parameter, `rows[i]` and `rows[j]`, a field and
   the whole.
3. **Early ways out:** `?`, a failed check, `break`, `exit`, Ctrl-C, inside `try` and `finally`. Finished once on each.
4. **An innocent program that suddenly fails.** One without `own`, `mut` parameters and `closed by` must not change.

## Order

| Task | Part | Needs |
|---|---|---|
| 1 | Syntax: `own` and `mut` at a parameter and in function types, `mut` at an argument, `own type`, `closed by` | (a) |
| 2 | Types: modes in function types, signatures, natives; which types are owned | 1 |
| 3 | The checker, straight code: handing over, lending for the time of a call | 2 |
| 4 | The checker, branches, loops, `match`, ways out | 3 |
| 5 | The end of the owner finishes the value; `let manual` goes | 4 |
| 6 | Lending for a change: paths, fields declared `mut`, value in and value out | 4 |
| 7 | Lambdas and local functions | 5, 6 |
| 8 | Type variables: `lent`, `own 'a` | 7 |
| 9 | `Buffer` | 6, 8 |
| 10 | The verifier: a `mut` parameter before and after | 6 |
| 11 | Prompt, documentation, page on trust, speed, everything once | all |

Tasks 1 and 2 change nothing that a program can use. From Task 3 on, the words are accepted only together with their
checks: **no version ever accepts `own` without checking it.** Until Task 8 is done they are an error outside of the
tests, "not available yet".

---

### Task 1: Syntax

**Files:** `src/frontend/syntax/{Syntax.hpp,ParserDecl.cpp,ParserLet.cpp,ParserExpr.cpp,Printer.cpp,PromptText}`,
formatter, highlighters, `src/ide/Words.cpp`.

- `(t: own Transaction)`, `(b: mut Buffer<i64>)`, `own Connection -> unit`, `append (mut long) line`,
  `own type Connection = { mut received: i64; … } closed by Connection.close`.
- `own` counts only in front of a type, `mut` at an argument only directly behind `(`. Both stay usable as words of a
  command.
- [x] Tests: parser, printer, formatter (twice gives the same), the prompt with a program called `own`.
  **There:** the parser and formatter tests of the front end, and each program in `tests/` is formatted twice. `own` is still a name:
  `let own = 1`.

### Task 2: Types

**Files:** `check/{Inference,InferrerTypes,Unifier,Scheme,Signatures,HeldTypes}`, `catalogue/OwnedKinds.hpp`.

- `FunctionType` of the checker gets `Passing`; the lowering to `typedtree::FunctionType` drops it (B2).
- A declared `closed by` is one more entry in `OwnedKinds`, which today only has those of the catalogue.
- `own type` is asked for, and wrong if superfluous, like `gc` (rule and hint as in `RuleCollectedTypes`).
- A `ref`, `lazy`, `seq` or `gc type` with an owned value in it is an error.
- [x] Tests: unification of modes, a signature written and read again, each row of "How the levels meet".
  **There:** `Unifier_test.cpp`, `Signatures_test.cpp`, and the modes in `Lending_test.cpp`.

### Task 3: The checker, straight code

**Files:** new `check/{Lending.hpp,Lending.cpp,LendingPaths.hpp,LendingPaths.cpp,RuleLending.cpp}` and tests.

- [x] Tests, each with its message and both places: used after it was handed over; handed over twice in one call;
  `f (mut a) a`; lent for reading and changed in one call; a lent value returned, stored in a field, a list, a `ref`.
  **There:** `Lending_test.cpp`.
- `LendingPaths`: the state of B5 for each path of B4, with `join`, `lend`, `end`, `take`. Pure data, tested alone and
  with random sequences against a simple model that keeps every way apart.

### Task 4: Branches, loops, ways out

- [x] Tests: handed over in one arm; in a loop from outside (error); taken apart by a `match`; `?` between two uses;
  `finally` that uses what its `try` hands over (error); a `break` behind a hand-over.
  **There:** `Lending_test.cpp`, and `LendingPaths_test.cpp` with random steps against a model.
- A loop is looked at until its state does not change, at most twice the number of its owned names; no recursion over
  the length of a program.

### Task 5: The end of the owner

**Files:** `check/{LowererBlock.cpp,Lowerer.hpp,Ownership.cpp,NotChecked.cpp,EffectWalkCommand.cpp}`.

- The set of names to finish at each end comes from `Lending` and goes to the cleanup that `let use` has. Order: the
  reverse of making; a pair closes both, last first.
- Each end counts as a call of the closing function there, with its effects.
- `let manual` is an error with a fix. The warnings of `OwnershipWarnings.cpp` whose reason is gone, go.
- [x] Tests at run time with a type whose closing function prints: each way out of Review focus 3 closes exactly once.
  A second Ctrl-C and a trap close nothing, as the design says.
  **There:** `tests/ownership/*exit*`, `leaving_*`, `ends_at_block`, `unnamed*`. On 27 December, `lent_when_an_argument_fails` was
  added (#330): a lent value was closed twice if a later argument failed.

### Task 6: Lending for a change

- Paths of fields and elements; a field declared `mut` is written through a `let mut` or `mut` name; a `where` of the
  type is checked at the end of each statement that wrote a field.
- Lowering: the callee gets a `ref` of its own (B2); the caller writes the new value back at once. A top-level `let mut`
  goes by value, too.
- [x] Tests: `swap (mut c.a) (mut c.b)`; `f (mut rows[i]) (mut rows[j])` (error, names `Buffer.swap`); a failed check in
  the callee leaves the caller's value as it was; `mut i64` given a `Port` (error).
  **There:** `Lending_test.cpp`; the last two were tried by hand on 27 December, and are right.

### Task 7: Lambdas and local functions

- A lambda directly in a call that gives all parameters may use owned and lent names, and lends them for the whole
  call. Everything else that keeps one is an error. Stage (a)'s `leavesHome()` and `kept` tell what keeps.
- No hand-over of an outer name; one that changes an outer name takes no parameter with a function in it.
- [x] Tests: each example of the design's "Lambdas", also behind `|>` and with a partial application.
  **There:** `Lending_test.cpp`, "Functions that can run more than once" and "that outlive what they use".

### Task 8: Type variables

- The limit `lent`, found from the body like `ordered` and `crosses`, written in signatures; `own 'a`.
- [x] Tests: `length connections` and `each` are right; `filter`, `sort` and `(x, x)` are errors; a loop over the library
  shows which functions have which limit, as a table in the test.
  **There:** `Lending_test.cpp`, with a table of all functions of the library that get a list of any type.

### Task 9: `Buffer`

- `make`, `length`, `get`, `set`, `append`, `swap`, `each`, `toList`, `ofList`, with contracts on the indices.
- [x] Tests, and a measurement against `list` for 10^3 to 10^6 elements.
  **There:** `tests/ownership/buffer*`. In millions of instructions for a whole program that reads all elements 20 times: 48 and
  61 with a list for 10^3, 58 and 75 for 10^4, 160 and 272 for 10^5, 1,172 and 2,758 for 10^6. A program with a buffer loads a
  module for it, which takes 6 million.

### Task 10: The verifier

- A `mut` parameter is two values for Z3: the one before, `old b`, and the one after. A call of such a function forgets
  what was known about the path, and learns the `ensures`.
- [x] Tests: a proof that needs `old`; a wrong one that must stay unproven; the random programs of `Lists` with `mut`.
  **There:** `Questions_test.cpp` and `tests/ownership/old`.

### Task 11: Everything once

- Session values at the prompt: a name that was handed over in one line is gone in the next.
- Documentation: `docs/language/ownership.md`, `memory-model.md`, `trust.md`.
- Time of `endo check` on the corpus: at most 5 % more. No program of the corpus without the new words changes.
- [x] The complete tests on Linux, macOS and Windows, and a read of the checker by somebody who did not write it.
  **Done:** all are green on master. Six reads of the checker in all; the one on 27 December found the five gaps below.

## What a reader found on 27 December

By somebody who did not write the checker. All five were accepted, and are errors now:

1. `Pos t`, with `type Pos = T where …`, gave the same value a second owner.
2. Conditions were not looked at: `assert`, `requires`, `ensures`, `invariant`, `decreases` and `where`.
3. `break` and `continue` lost a value that was on its way into something in the same expression.
4. `?|` dropped an `Error` with a value that has to be closed.
5. A function behind `closed by` could fail before it took its value apart, and lost the parts.

Not looked at yet: owners in properties, Ctrl-C while threads run, and proofs with owners.

## Left for later

Threads (c), linear memory (d), counting (e), the collector (f), `Thread.scope`, subscripts, `own` in a session file's
top-level functions beyond parameters.
- Converting a value with one owner. It would have to be handed over, and be closed if the condition does not hold.
- Better messages: a union that closes itself without `let rec` is told that its effects are not known, and an owner at the top level
  of a module that `let use` is not supported there.
