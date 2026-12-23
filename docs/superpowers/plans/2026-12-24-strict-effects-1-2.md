# Strict Effects and Endings 1.2 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** `endo check`, the editor and every run reject a program whose signatures hide what it touches, or that may run
forever without saying so, and one analysis decides who closes an open file.

**Architecture:** Three new analyses stand between type inference and the lowering: *endings* (which recursion and loops
end), *effects* (a graph of effect sets over the finished types), and *ownership* (what an arm closes). Type inference itself
does not change. The rules report from the three results, and the lowering only reads the ownership. The new errors stay
off behind one constant until the programs in the repository are converted.

**Tech Stack:** C++23, CMake presets, Catch2, endo-test. No new dependencies.

**Spec:** `docs/superpowers/specs/2026-12-22-strict-verified-language-design.md` ("the spec"), sections "Effects", "Loops and
recursion", "Exported functions", "Mutable state", "`endo check`", "Stages". The plan before this one is
`docs/superpowers/plans/2026-12-22-strict-front-end-1-1.md`.

## Decisions

| # | Decision | Reason |
|---|---|---|
| D1 | Effects are inferred in a **pass of their own behind `infer()`**, not in the `Unifier`. Every `->` in the type of an expression gets a set. A value that flows from one place to another adds "this set is contained in that one", also through lists, records and type arguments; parameters of functions go the other way. The smallest solution counts | Unification makes sets equal, so a pure function would not fit where `uses net` is allowed. Plain types stay as they are, as does everything built on them |
| D2 | A function's type has, for each `->`, a set and the numbers of **parameters whose effects are added** (`LatentEffects`). At a call, the effects of the argument take the place of the number. Every function, also a local one, is generalised in this way; inside its own recursive group it is not | This is the spec's "added at the call", also for `map f` and for a closure that a function returns |
| D3 | The spec's rule that a stored or returned `f` must state its effects is an error only where a type is **written**: exported functions, record fields, annotations. Private functions and those of scripts are inferred, also if they return `fun x -> g (f x)` | The rule keeps signatures honest. Where there is no signature it would only refuse right programs |
| D4 | Callers count the effects that a function **declares**, if it has a `uses` line or is exported. An error names the first call that brings a missing effect, notes name the others and the way to the origin | One missing word gives one error, not one for each caller |
| D5 | A **missing or incomplete `uses` line** is an error with the complete line to paste. `endo check --fix` writes it, and the editor offers it. `endo format` never changes effects. Typed lines declare nothing. When the prompt loads `init.endo` or a sourced file, it is a warning and the file still runs | Safety that is not in the way: a shell must start after an update |
| D6 | A declared effect that nothing uses is a warning in scripts, session files and private functions, never for an exported function | Less permission is better, but an interface may promise more than it needs today |
| D7 | `process` in a set hides all others: `uses process, net` is accepted, and suggestions write `uses process` | The spec: `process` implies every other effect |
| D8 | **Completers need no new type.** `Completion.register` keeps its type; its function is a parameter without `uses`, so the effects count for the file that registers it, as in `uses process, state`. There is no limited set for completers | Six shipped files have such lines already. A limit such as "no net" guarantees nothing beside `process` |
| D9 | A `ref` is **local** if it is bound by `let r = ref …` and only mentioned as `r.value` and `r <- …`, also in a lambda that does not leave the function. Every other `ref` has the effect `state`, where it is made and where it is used | Short to explain. It can ask for `state` where a finer analysis would not; it never forgets one |
| D10 | A module may have a top-level `let mut`, or `let r = ref <pure value>`. Everything else in its top-level code must be pure and end | It runs once, so "two equal calls give two cells" does not apply |
| D11 | **The border of endings:** shown without a proof is what passes on only a *part* of a list or union. A whole number that shrinks or grows by a literal and that some condition looks at, and every written `decreases`, is *accepted and waits for a proof*. All else has the effect `diverge`. Task 5 has the table | Nobody gets stuck: what is not recognised can say `uses diverge`, and `--fix` writes that |
| D12 | `decreases` no longer keeps a program from running. It leaves the tree's list `notChecked`; `endo check` counts it as waiting. Conditions (`requires`, `ensures`, `invariant`, `where`, `assert`, `assume`) stay in the list | `Prelude.mergeAll` needs a measure, and the counting form runs without any check as well. Whoever writes more must not get less. The check at run time that the spec wants needs a new mark, so it comes with 1.3 (open question 2 of the report) |
| D13 | The effects of a built-in function stand at its `val` in `Natives.endoi`, those of a library function in its `uses`, those of a **command** in the table `BuiltinCommands`. Checker and engine read the same places | Commands have no `val` |
| D14 | **Ownership is computed once on the source**, not for each copy of a generic local function. A value whose type is a variable belongs to whoever gave it | Top-level generic functions work like that today; local ones differed |
| D15 | `endo check --signatures` writes `Tools.endoi` in the language of `Natives.endoi`, with the names of parameters: `val load : (path: str) -> result<Config, Error> uses fs.read` | A parser for it exists, so a test can read back what was written |
| D16 | **Structured data with a type in files (R38) is not in this plan.** The error that says "only at the prompt" stays | It needs a new native that gives a JSON value, and code made from a type. Both are independent of effects and belong to a plan agreed with the engine |
| D17 | **Version 5 of the tree comes last, after the switch.** It has effects on functions and `main`, not inside function types | Types are equal exactly if their ids are. Effects in them would make equal types differ, in the validator and in the engine. Before that, `CheckResult::effects` and `PromptPart::effects` give the engine the sets it needs to refuse a program |

## Global Constraints

- Start from `master` with strict front end 1.1 and the prompt front end (`feature/prompt-front-end`). Tasks 1 to 5 need only
  `fd52dfc3` and can begin before the prompt lands. **Nothing here may hold up the switch.**
- Off limits: `src/CoreVM/`, `src/endo-language/codegen/`, `CompileToIR.*`, `CompileToWasm.*`, `wasm_bridge.cpp`, and how `src/shell`
  runs programs. `src/frontend` and `src/typedtree` never link CoreVM. `src/codegen` and `src/runtime` (apart from
  `library/`) belong to the engine.
- **Every task leaves a working main line.** Until Task 11, `DefaultEffectChecks` is `EffectChecks::Off`: `endo` reports exactly
  what it did before, and nothing of the effect pass runs. Tests pass `EffectChecks::On`.
- The effects, in this order everywhere: `console`, `fs.read`, `fs.write`, `net`, `process`, `env`, `clock`, `random`, `state`, `diverge`.
- `AGENT.md` applies: `std::expected`, no C-style loops, Doxygen on public declarations, `CamelCase` constants without `k`, no
  `NOLINT`, warnings are errors, dependencies through constructors, **tables instead of repeated branches**, `clang-format`.
- No analysis may recurse over the length of a program or a list; the depth of expressions is limited to 256 by the parser.
- Not in this plan: contracts, conditions, value parameters, lemmas, marks of 1.3, Z3.
- Every commit message ends with `Signed-off-by: Christian Parpart <christian@parpart.family>`.
- **Lean gates.** A task builds and tests what it changes; Task 12 runs everything once.

"Run test X" means
`cmake --build --preset clang-debug --target X && ctest --preset clang-debug -R '^X$' --output-on-failure`. While working on one
part, run the binary with the name of the test case. On a Mac: `export PATH=/opt/homebrew/opt/llvm@23/bin:$PATH` and
`cmake --preset clang-debug -DENABLE_CLANG_TIDY=OFF`.

## Review Focus

1. **A function that takes a detour:** through a list, a record, `id`, a type argument, `map (map f)`, `>>` or a partial
   application. Its effects must arrive at the call. A lost effect is the one mistake that nobody would notice. Task 4.
2. **One mistake, one error:** a helper without `uses net` that thirty functions call. Task 6.
3. **An old `init.endo` without a `uses` line** at the first start after the update: the shell starts, everything in the file
   runs, one warning. Task 8.
4. **`--fix` on real files:** a `#!` line, CRLF, a byte order mark, no line break at the end, comments above the first
   statement, a file that cannot be written, a second run that changes nothing. Task 7.
5. **Generated code:** 2,000 functions that call each other in a row, a group of 200 with `and`, a type with many thousand `->`.
   The time grows with the size, and nothing overflows. Tasks 4 and 5.

## Files

| Path | Responsibility | Task |
|---|---|---|
| `src/typedtree/{EnumSet,Effects}.hpp`, `Effects.cpp` | Effect names and sets, shared with the engine | 1 |
| `src/frontend/check/EffectScheme.*` | Effects of a function type, and writing them | 1 |
| `src/frontend/catalogue/{Catalogue.*,BuiltinCommands.hpp}` | Effects of built-ins | 1 |
| `src/frontend/check/Ownership*.{hpp,cpp}` | Who closes an open file | 2, 3 |
| `src/frontend/check/EffectGraph.*` | Sets, "contained in", the smallest solution, causes | 4 |
| `src/frontend/check/{Effects,EffectWalk*}.*` | Effects of a file | 4 |
| `src/frontend/check/Endings*.{hpp,cpp}` | Which recursion and loops end | 5 |
| `src/frontend/check/EffectRules.*`, `src/frontend/Fixes.*` | Errors, and their corrections | 6 |
| `src/shell/CheckCommand.cpp` | `--fix`, `--signatures`, the report | 7, then 9 |
| `src/frontend/prompt/*` | Effects from line to line | 8 |
| `src/frontend/check/Signatures.*` | Text of a `.endoi` | 9 |
| `src/lsp/StrictLspServer.*`, `src/ide/Hover.cpp` | Quick fix, hover | 10 |

**Order**

| Step | Tasks side by side | They need |
|---|---|---|
| A | 1 · 2 | master |
| B | 4 · 5 · 3 | 4 and 5 need 1; 3 needs 2 |
| C | 6 | 4, 5; 2 (both change `Checker.cpp`) |
| D | 7 · 8 · 10 | 6; 8 also the prompt front end |
| E | 9 · 11 | 9 needs 7; 11 needs 3, 7, 8 |
| F | 12 | all before |
| G | 13 | the switch, and the engine's agreement |

New source files go into the `CMakeLists.txt` of their folder; tasks side by side add their lines at different places of the
list, and whoever merges second keeps both.

---
