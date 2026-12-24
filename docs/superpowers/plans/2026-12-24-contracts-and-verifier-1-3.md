# Contracts and the verifier (1.3): implementation plan

**Goal:** `endo check --prove` proves that a file cannot crash and keeps its contracts, or names each place that it
cannot prove, with an input that fails where the solver has one. A program with contracts runs, and what is not proven is
checked while it runs.

**Spec:** `docs/superpowers/specs/2026-12-22-strict-verified-language-design.md`: "Contracts", "Dependent types",
"Lemmas", "`assert` and `assume`", "The verifier", "Solver trial". Every rule there counts. This plan says how, and where
it does less at first.

**State it starts from** (`effects/convert-programs`): the tree marks each place that needs a proof
(`typedtree::Mark`: overflow, divisionByZero, index, narrowing, shiftAmount, negativeExponent, unreachable). The code
generator takes a `ProofTable` and leaves out the check of each mark that is `Proven`. Clauses are parsed and their names
resolved, but they have no types. A function with one is in the tree's list `notChecked`, and is not compiled.

## Decisions

| # | Decision | Reason |
|---|---|---|
| P1 | **The verifier for today's marks comes before contracts.** The spec lists them the other way round | It needs no change of the language or the tree, so it can be used and tested at once, and it tries the solver on simple questions first. Contracts then only add facts and claims |
| P2 | The verifier works on the **typed tree**, not on the source | The tree has all types, no syntactic sugar, and it is what runs. What is proven about it holds for the code |
| P3 | `endo check --prove` first; without it `endo check` stays as it is. Whether proving becomes the default is the owner's decision once the corpus has been measured | By the spec `endo check` fails on everything unproven. Today nearly every program with `x + 1` would |
| P4 | What the verifier does not understand is an **unknown value of its type**, never a guess, and a claim about it stays open | No silent pass |
| P5 | A `let mut` is followed exactly in straight code. At a loop, everything that its body assigns is forgotten, and then its condition and `invariant` are known again. Every `ref` and every `let mut` of the top level is forgotten at each call with `state` | The rules of the spec under "Mutable state" |
| P6 | Integers in questions are unlimited, with the range of their type as a fact. Floats are unknown values at first | As in the trial. Z3's floats are slow, and floating point has no marks |
| P7 | Lists and texts have a length and elements by index; strings nothing but their length | Enough for `xs[i]` and `length`. Recursive definitions of list functions come with contracts, as the trial found |
| P8 | Version 5 of the tree has both the effects (plan 1.2, Task 13) and the checks of clauses | One change of the interface instead of two |
| P9 | A clause becomes a node `check` with a mark of the kinds `requires`, `ensures`, `where`, `invariant`, `assert`, `assume` | The proof table, the generated code and the messages for failed checks then work as for the other marks |
| P10 | Proof results are read only from the user's cache folder, with a key of the question, the solver and its limits | The spec. A project cannot bring a faked proof |

## Part A: the verifier for today's marks

- [ ] **A1. Questions** (`src/verifier/Term.hpp`, `Obligation.hpp`): terms with a sort (integer, truth value, list,
  opaque), facts, one claim, and the mark. No text of a solver in here. Unit tests on building and printing them.
- [ ] **A2. The solver behind an interface** (`Solver.hpp`, `SmtLib.cpp`, `Z3Solver.cpp`): writes SMT-LIB 2, runs Z3 through
  the injected `ProcessManager`, with a limit of steps and a hard limit of time. `Proven`, `Disproven` with values for the
  names of the program, `Unknown` with a reason. A scripted solver for tests; a small set with the real one, which is left
  out with a message if there is none.
- [ ] **A3. From the tree to questions** (`Obligations.cpp`): a walk in the order of evaluation that carries what is known.
  Tests first, as rows of source, mark and verdict: `if b != 0 then a / b`, `match`, guards, `&&` and `||`, `for i in 0..n`,
  early ends (`?`, `exit`, `break`), shadowed names, `let mut` in straight code and around a loop, lambdas, `try`,
  `finally`, `lazy`. For each of them **also a wrong program that must not be proven**.
- [ ] **A4. `endo check --prove`:** messages as in the spec with `fails for: …`, a summary line, JSON, exit status 1 if
  anything is open.
- [ ] **A5. Runs use proofs:** results in the cache folder, `--fresh`, and `ProofTable` for the code generator. A test that
  the check of a proven place is gone, and that a changed line brings it back.
- [ ] **A6. Soundness test over the corpus:** each program of `tests/` that runs is run with all its checks. No mark that was
  proven may ever fail. This does not depend on the encoding, so it finds what no row foresaw. Then the same with random
  small programs.

## Part B: contracts

- [ ] **B1. Types in clauses.** Conditions are inferred like other code of the type `bool`; integers count as `bigint`; only
  pure functions that are shown to end. An error in a clause is an error of the file.
- [ ] **B2. Version 5 of the tree:** `check`, the new kinds of marks, and the effects of plan 1.2, Task 13. Versions 3 and 4
  can still be read.
- [ ] **B3. Lowering and running:** `requires`, `ensures`, `invariant`, `assert`, `assume … because`. `notChecked` gets
  shorter with each.
- [ ] **B4. Types with a condition:** `where` at parameters, results, fields and names; `Port x`, `tryPort x`; a condition
  is checked where a value of the type is made.
- [ ] **B5. The verifier uses them:** `requires` is a claim at each call and a fact in the body; `ensures` the other way round;
  pure functions with their definition, unfolded a fixed number of times; recursive ones as recursive definitions for
  the solver. `keepCheck` for whatever rests on something unproven.
- [ ] **B6. Endings:** a `decreases` and a counter that waits for a proof become claims; without one, a check when it runs.
- [ ] **B7. Lemmas**, and the error for conditions that can never be true together.
- [ ] **B8. Value parameters** (`Vec<'a, 'n>`).

## Part C: shipping

- [ ] **C1.** One fixed version of Z3 with each package, with its notice (#251); an own one with `ENDO_Z3`.
- [ ] **C2.** Pages: "Proofs", and the warning on `type-system.md` goes away. `ROADMAP-Language.md`.
- [ ] **C3.** Measure: how much of the corpus is proven without a clause, and the time that takes.

## Review focus

1. **A proof that is wrong.** A6 and the wrong twin of each row in A3 are there for it. Everything else is a nuisance; this
   breaks the promise.
2. Facts that outlive an assignment, a call or a jump.
3. The order of evaluation, and what is known in a `finally`.
