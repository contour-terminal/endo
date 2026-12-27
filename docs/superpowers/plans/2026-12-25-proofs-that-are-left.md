# The Proofs That Are Left (endo#279) Implementation Plan

> **For agentic workers:** do one task after the other, each with tests first. Steps use checkboxes.

**Goal:** every condition that the language can say is checked and can be proven. Then "is read, but not checked" is gone
from the documentation, and #279 can be closed.

**Design:** [the approved design](../specs/2026-12-22-strict-verified-language-design.md), "Types with conditions", which
has value parameters, conditions inside of other types and conditions of function types. Nothing here needs a new decision
of the owner.

**Where we stand:** `endo FILE` runs only what is proven, proofs are kept, and an author can write steps of a proof. A
script with one of the forms below is refused today. So this is about programs that cannot be written yet, not about a hole
in safety.

## Decisions

| # | Decision | Reason |
|---|---|---|
| P1 | **A type with value arguments is its base type and a condition at the place where it is written:** at a parameter a `requires`, at a result an `ensures`, at a `let` or a field a check. Inside, it is known | The design: "plain types alone decide whether a program is well-typed, and a mismatch in a value is a duty to prove". The unifier stays as it is |
| P2 | The condition of `type Below<'n: i64>` becomes a function with one more parameter for each value | Conditions are functions already (`Below where`); nothing new for the code generator or the prover |
| P3 | In a signature, `'n` is computed from the first parameter whose type has an equation for it, such as `length self == 'n`. Without one, it is an error that names the parameter | The design asks for it, since the value does not exist while a program runs |
| P4 | `Below 1` without a written type is right, and says nothing about its value: the condition is looked at where the type is written, and whoever wants a `Below<3>` asks for it there. There is no `tryBelow`. (Changed while it was built; an error would refuse `f (Below 1)`) | Nothing can rely on what was not looked at |
| P5 | A condition inside of a type is a walk over the value: `Option` and `result` by a `match`, a tuple by its parts, a list by `forall` as today. Generic types of a program are left out: a named type as the argument, `Box<Port>`, does the same (endo#297) | One table row for each kind of type |
| P6 | A condition around a type variable, as in `{ value: 'a where … }`, stays an error, with a better message: only operations with a limit such as `ordered` could stand in it | It has hardly any use, and would make each condition function generic |

## Order

| Task | Part | Needs |
|---|---|---|
| 1 | A program without its proven checks does the same as with them | endo#297 |
| 2 | Value parameters: declared types and their condition functions | |
| 3 | Value parameters at parameters, results, `let` and fields | 2 |
| 4 | Value parameters computed from an equation | 3 |
| 5 | Conditions inside of other types | |
| 6 | Conditions of function types | 5 |
| 7 | `let mut` at the top level of modules and of the prompt | |
| 8 | What the corpus still cannot prove, and documentation | all |

---

### Task 1: With and without the proven checks

`--omit-proven-checks` trusts the prover. An overflow without its check goes on silently with a wrong number, so here a
mistake would hurt most.

**Files:** `src/verifier/Soundness_test.cpp`, `scripts/check-random-proofs.py`.

- [x] Each random program runs twice, with an empty table of proofs and with the one of `tableOf()`. Result, failure and
  output have to be the same.
- [x] A test of the test: a table with one entry too many is found.

### Task 2: Declared types with value parameters

**Files:** `src/frontend/check/{TypeConditions,Lowerer,LowererFunction,NotChecked}.cpp`.

- `functionsOf()` gives up on such a type today. It makes `Below where (self: i64) ('n: i64)` instead (P2).
- [x] Tests: the function in the typed tree for one value, for two, together with a type parameter
  (`Vec<'a, 'n: i64>`), and for the condition of a field.

### Task 3: Where such a type is written

- A parameter, a result, a `let`, a field, the part of a case. The values are numbers, names that are known there, or
  expressions in parentheses. They must be pure and must not fail.
- [x] Tests that are right: `pick (xs: list<i64>) (at: Below<3>)` with `requires length xs == 3` proves its index;
  `Below<3>` given to a function that wants `Below<5>`.
- [x] Tests that are wrong: the other way round; a value that names a `let mut`.

### Task 4: `'n` in a signature

- [x] Tests: `zipSame (xs: Vec<'a, 'n>) (ys: Vec<'b, 'n>)` proves every index of `ys` from the length of `xs`; two
  equations for one `'n` are a duty; none is an error (P3); recursion with `('n - 1)`.
- [x] Random programs with vectors, checked against a simple model, as for lists.

### Task 5: Conditions inside of other types

- `option<(i64 where self > 0)>`, `result`, tuples, the arguments of a generic record, and their combinations (P5). The
  walk is made without recursion over the depth of a type.
- What comes out again is known: `addKnown()` of endo#297 already does that for named types.
- [x] Tests: each kind once right and once wrong, nested twice, at a parameter and at a result.

### Task 6: Conditions of function types

- `(f: (i: i64 where i > 0) -> i64)`: who calls `f` has to prove the condition, and whoever passes a function on proves
  that its own condition is not stricter. Without a condition in the type, a `fun` with one is refused, except for the
  calls that are known today (`map`, `filter`, …).
- [x] Tests: a stricter one refused, a weaker one accepted; the example of the page about contracts.

### Task 7: `let mut` at the top level

- In a module and at the prompt, a function of later code can change it. So each function that writes it proves the
  condition at its end, and each one that reads it knows the condition.
- [x] Tests: two files; two lines of the prompt.

### Task 8: The rest

- The corpus had 1,833 programs that can be proven at all, and 1,598 were, before endo#297. Count again, and sort what is
  left: programs that really can fail, not-a-number, and gaps. Each kind of gap becomes a row here or an issue.
- **Counted on 25 December:** of 1,689 test programs without a mistake, 1,645 are proven (97 %). What is left really can
  fail, such as a function that adds 1 to any number, or has no measure. Three kinds of gaps were closed: a script's own
  `let mut`, a `fun` that is called on the spot, and that no list or text has 2^48 elements. One stays open: what is in a
  `ref`.
- [x] `docs/language/contracts.md`: "What Does Not Work Yet" only keeps rules that are meant so.
- [x] Time of `endo check` on the corpus: at most 5 % more. **Measured on 27 December:** before and after endo#299, on the 1,683
  test programs that both accept, 0.1 % more instructions.

## Left out on purpose

- Proven checks stay in the running program, unless `--omit-proven-checks` says otherwise (the owner, 25 December).
- `requires` at a plain value: a `where` in its type says the same.
- A type used above its declaration: its condition could then rest on itself.
