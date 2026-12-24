# Ownership, Stage (a): The Early Rules Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** No program can be written any more that a later stage of the ownership design would have to refuse, and one
page says what is trusted and which holes are known.

**Architecture:** Three small rules of the checker (reserved names, the mark `gc`, constants that are not a number)
stand beside the existing ones in `checkRules()`. Two more (the effect `gc`, and "holding counts as using") extend the
walk of plan 1.2. The checks of floats at run time come last, as a change of the typed tree that the engine agrees to.

**Tech Stack:** C++23, Catch2, endo-test. No new dependencies.

**Spec:** `docs/superpowers/specs/2026-12-24-ownership-and-threads-design.md` ("the design"), sections "Level 1",
"Floats without not-a-number", "Rules that come early", "Stages" (a). It extends the spec and
`docs/superpowers/plans/2026-12-24-strict-effects-1-2.md` ("1.2", with its decisions D1 to D22).

This plan was written against `effects/joined` at `1db2c82b` and `effects/fix-2` at `ebc87e71`, by reading only.

## Decisions

| # | Decision | Reason |
|---|---|---|
| A1 | **E4 needs no task.** `effects/fix-2` has it since `211c2d06`: `'h' is given out twice`, for `Some (h, h)` and `Some [h; h]`, with `errors/owner_given_out_twice.endo`. E6 is done too (`EffectInfo::implies`). E8 goes into Task 11 of 1.2 | Checked in the code |
| A2 | **E5 reserves names only where they would clash later.** As names of types: `own`, `crosses`, `lent`, `ieee32`, `ieee64`. As names of values, functions and parameters: `unsafe`, `extern`, `ieee32`, `ieee64`, `tryIeee32`, `tryIeee64`, `tryF32`, `tryF64`. Fields stay free, and `gc` everywhere: it only stands in front of `type` and in a `uses` line, where no name of the user can stand | `gc` is a likely name of a function. `crosses` and `lent` are limits later, and in `type Loan<'n: lent>` a type stands at that place today |
| A3 | `gc type Node = …`: `gc` is a contextual word that counts only in front of `type` on the same line | Nothing else changes for a value or program called `gc` |
| A4 | A missing or superfluous `gc` has a **hint, no automatic fix** | D20: what a type promises is changed by a person |
| A5 | The mark is asked for from the start; the effect `gc` is counted where a value of a marked type is built: a record, a `with`, a case that holds something | Every circle goes through a declared type, so nothing else can close one |
| A6 | A function does not count as holding what is in its type (arguments, result); a `lazy` and `seq` count | A `ref` cannot hold a function; for `lazy` and `seq` the simpler rule asks for a mark at worst |
| A7 | **"Holding" passes only `state`**, and the numbers of parameters whose effects are not known, never `console` and the like | `fun () -> (println, 1)` prints nothing |
| A8 | The limit `crosses` is found from the body, reported at the call and written by `--signatures`, exactly as `refFree` (D21). It implies `refFree`. There is no way to write it in a program yet | There is none for `ordered` and `refFree` either; it comes with threads |
| A9 | A constant is what is made of number literals, `+ - * / % **`, negation and parentheses. Names are not followed | One rule that anybody can predict; the checks at run time find the rest |
| A10 | The type `ieee64` itself is not built here | Its first users are buffers of bytes, stage (d) |
| A11 | **A named type is looked through and never marked.** `type Next = ref<option<Item>>` stands for what it is made of; the mark belongs to the records and unions on the circle | A named type cannot be made of itself, so every circle has a record or union on it, and only those are built (A5) |
| A12 | **An imported type whose parts are not known counts as standing under a `ref`**, with all its parameters, and the message says why | What is not known counts as all (R161) |

## Global Constraints

- **Nothing here may hold up pull request A, the switch, or a gate of 1.2.** A task that is not ready waits.
- Off limits until the switch: `src/CoreVM/`, `src/endo-language/codegen/`, `CompileToIR.*`, `CompileToWasm.*`,
  `wasm_bridge.cpp`, and how `src/shell` runs programs. `src/codegen` and `src/runtime` (apart from `library/`) belong
  to the engine's session: Task 3 needs its yes for one function, Task 8 for all.
- `AGENT.md` applies: tables instead of repeated branches, `std::expected`, no C-style loops, Doxygen on public
  declarations, `CamelCase` constants, no `NOLINT`, warnings are errors, `clang-format`.
- No analysis recurses over the length of a program or a list of types.
- **Lean gates.** A task builds and tests what it changes; Task 7 runs everything once.
- Every commit message ends with `Signed-off-by: Christian Parpart <christian@parpart.family>`.

"Run test X" means `cmake --build --preset clang-debug --target X && ctest --preset clang-debug -R '^X$'
--output-on-failure`. On a Mac: `export PATH=/opt/homebrew/opt/llvm@23/bin:$PATH`,
`cmake --preset clang-debug -DENABLE_CLANG_TIDY=OFF`, and the linker flags with Xcode's `libLTO.dylib` that the ledger
of 1.2 names.

## Review Focus

1. **A `ref` that hides in generic code:** through a callback, a record, a partial application, an import. It must end
   in an error at the call, never in silence. Task 6.
2. **An innocent function that suddenly needs `state`:** a lambda that is only passed to `map` and uses a local `ref`,
   or one that holds `println`. Nothing may change for them. Task 5.
3. **A type from another module on the way of a circle:** `Tools.Cell<Loop>`. Task 2.
4. **`gc` as a program or value at the prompt:** `gc --prune`, `let gc = 1`, `gc 5`. Task 2.
5. **Many types:** 5,000 that refer to each other in a row, in a circle, and as a net. Time grows with the size. Task
   2.

## Order

| Task | Needs | 1.2 has to be finished? |
|---|---|---|
| 1 Reserved names | the main line after the switch | no |
| 2 The mark `gc` | the same | no, but it meets Tasks 5a and 9 of 1.2: whoever merges second adds `gc` to `Endings_test.cpp:226`, and writes the mark in `Signatures.cpp` with its test |
| 3 Constants, `parseF64 "nan"` | the same | no |
| 4 The effect `gc` | 2, and `effects/joined` with its rounds `fix-2` and `fix-10` on the main line | Tasks 1 to 10; before Task 13, so that version 5 of the tree has eleven names |
| 5 Holding counts as using | 4, since both change `EffectWalk*` | **yes, through Task 11**: its own run of `--fix` is then small |
| 6 The limit `crosses` | 5 | yes, as 5 |
| 7 The page on trust, and everything once | 1 to 6, and Task 12 of 1.2, whose pages it links to | yes |
| 8 Floats are checked when a program runs | 3, the switch, the engine's agreement, Task 13 | yes |

Tasks 1 to 3 can start at once after the switch, side by side: each adds a row to `Rules` and a file to
`CMakeLists.txt`, and whoever merges second keeps both.

---

### Task 1: Reserved names

**Files:**
- Create: `src/frontend/check/RuleReservedNames.cpp`, `tests-strict/errors/reserved_name.endo`
- Modify: `src/frontend/check/{RuleParts.hpp,Rules.cpp,Rules_test.cpp}`, `src/frontend/CMakeLists.txt`,
  `docs/strict/language/lexical-elements.md` ("Reserved Words")

**Interfaces:**
- Produces: `void checkReservedNames(RuleInput const& input, Reports& reports);`, a row in `Rules`.

- [ ] **Step 1: Write failing tests:** rows in `Samples` of `Rules_test.cpp`. The message is
  `'NAME' is reserved for a later version of the language`, the hint `choose another name`.

  | `wrong` | place | `right` |
  |---|---|---|
  | `type own = { x: i64 }` | 1:6 | `let own = 1` and `println own` |
  | `type ieee64 = \| A` | 1:6 | `type R = { ieee64: i64; unsafe: bool }` with a use |
  | `type lent = i64 where self >= 0` | 1:6 | `let lent (x: i64) = x` |
  | `type crosses = { x: i64 }` | 1:6 | `let crosses = 1` and `println crosses` |
  | `let tryF64 (x: i64) = Some x` | 1:5 | `let tryFloat (x: i64) = Some x` |
  | `let unsafe = 1` | 1:5 | `let safe = 1` and `println safe` |
  | `let extern (x: i64) = x` | 1:5 | `let gc (x: i64) = x` |
  | `let f (ieee32: i64) = ieee32` | 1:8 | `let f (gc: i64) = gc` |
  | `match Some 1 with \| Some unsafe -> println unsafe \| None -> ()` | the name | the same with `safe` |
  | `println (fun tryIeee64 -> 1)` applied | the name | the same with `x` |

  Also: a definition in an inline module, an `as`, a property, `let mut`, and that a *use* of an unknown `ieee64`
  keeps today's one message.
- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: FAIL.
- [ ] **Step 3: Implement.** One `constexpr` table of `{ name, isType, isValue }` with the rows of A2. Types through
  `forEachType`, all others through each `NamePattern`, property and function name; the declaration is reported, once.
- [ ] **Step 4: Run test `test-endo-frontend`, then `ctest --preset clang-debug -R '^endo-test-strict'`.** Expected:
  PASS. By a search, no program in `tests-strict`, `examples`, `data`, `scripts` and the library uses one of the eight
  words of the design, `tryF32` or `tryF64` as a name (the words occur in comments only), so nothing has to be
  converted.
- [ ] **Step 5: Commit** `feat(frontend): names that a later version of the language needs are reserved`.

### Task 2: The mark `gc`

**Files:**
- Create: `src/frontend/check/{TypeCircles.hpp,TypeCircles.cpp,RuleCollectedTypes.cpp}`,
  `tests-strict/types/gc_type.endo`, `tests-strict/errors/{gc_missing,gc_not_needed}.endo`
- Modify: `src/frontend/syntax/{TokenCursor.hpp,TokenCursor.cpp,Syntax.hpp,Parser.hpp,Parser.cpp,ParserDecl.cpp,
  ParserNatives.cpp,PromptStart.cpp,Printer.cpp}` with `ParserDecl_test.cpp`, `ParserNatives_test.cpp`,
  `PromptStart_test.cpp`;
  `src/frontend/check/{RuleRecursiveTypes.cpp,RuleParts.hpp,Rules.cpp,Rules_test.cpp,Modules.hpp,
  Modules.cpp,Signatures.cpp,Signatures_test.cpp}`; `src/format/LayoutStmt.cpp` with its test;
  `src/ide/{Words.cpp,Documentation.cpp}`; `docs/strict/language/{type-system,memory-model,grammar}.md`

**Interfaces:**
- Produces: `Word::Gc` (contextual); `std::optional<SourceRange> TypeDecl::collected`, the place of the `gc`;
  `bool ModuleType::isCollected`; `Follower::TypeWord`; and

  ```cpp
  /// How a type gets hold of itself.
  enum class CircleThrough : uint8_t { FunctionArgument, RefContent };

  /// A type that another one mentions at a place that matters.
  struct CircleMention
  {
      uint32_t circle = 0;     ///< The same for all types that lead to each other.
      std::string by;          ///< The type that mentions it.
      std::string through;     ///< The field or case around it.
      SourceRange range;       ///< Where.
  };
  struct TypeCircles
  {
      std::vector<CircleMention> mentions;                 ///< In the order of the source.
      std::vector<std::pair<syntax::TypeDecl const*, uint32_t>> types; ///< Those of the file with their circles.
  };
  [[nodiscard]] TypeCircles findTypeCircles(RuleInput const& input, CircleThrough through);

  void checkCollectedTypes(RuleInput const& input, Reports& reports);
  ```

- [ ] **Step 1: Write failing tests for the syntax.** `gc type N = { x: i64 }` prints as `(type gc N …)`; also behind
  `///`, in an inline module, and as the next definition after a missing bracket (`startsDefinition`). Not a mark:
  `let gc = 1`, `gc 5`, and `gc` on a line of its own above `type`. At the prompt, `gc type N = { x: i64 }` is a
  definition, and `gc --prune` and `gc` are commands. `Natives.endoi` accepts `gc type`. The formatter keeps `gc type`
  on one line.
- [ ] **Step 2: Write failing tests for the rule** in `Rules_test.cpp`:

  | Program | Expected |
  |---|---|
  | `type Node = { name: str; next: ref<option<Node>> }` | 1:6 `a 'Node' can reach itself through 'next', so counting alone would never free it`, hint `write 'gc type Node', or refer to others by a number or a name` |
  | the same with `gc type` | right |
  | `gc type Tree = { label: ref<str>; children: list<Tree> }` | 1:1 `a 'Tree' cannot reach itself through a ref, so it needs no 'gc'`, hint `write: type Tree = …` |
  | `type Cell<'a> = { content: ref<option<'a>> }` | right |
  | that, and `type Loop = { self: Cell<Loop> }` | the error at `Loop` through `self`, none at `Cell` |
  | `Tools.Cell<Loop>` with `Cell` in another module | the same |
  | `type A = { b: B }`, `type B = \| Back of ref<list<A>> \| End` | one error for each, `A` through `b`, `B` through `Back` |
  | `type S = { next: unit -> S; n: ref<i64> }` | right (A6) |
  | `type L = { r: ref<option<lazy<L>>> }` | the error (A6) |
  | `type Pair<'a> = { one: ref<'a>; two: Pair<'a> }` | right: the circle does not go through the `ref` |
  | `type Slot<'a> = (ref<option<'a>>) where true`, `type Node = { next: Slot<Node> }` | the error at `Node` through `next`, none at `Slot` (A11) |
  | `type Next = (ref<option<Item>>) where true`, `type Item = { next: Next }` | the error at `Item` only |
  | `gc type Next = (ref<option<Item>>) where true` with `gc type Item` | 1:1 `'Next' stands for another type, so it cannot be marked with 'gc'`, hint `mark the records and unions that it is made of` |
  | `Tools.Slot<Node>` with `Slot` in another module | the error at `Node` (`ConversionParts::base`) |
  | `type A = { c: Cell<B> }`, `type B = { a: A }` | both, `A` through `c`, `B` through `a` |
  | `type Wrap<'a> = { inner: Cell<'a> }`, `type Loop = { self: Wrap<Loop> }` | the error at `Loop` only |
  | `type Chain<'a> = { item: 'a; rest: option<Chain<ref<'a>>> }`, `type K = { c: Chain<K> }` | the error at `K` only |
  | `type P = { both: (i64, ref<list<P>>) }` | the error |
  | `type DList<'a> = { v: 'a; prev: ref<option<DList<'a>>> }`; the same with `gc type` | the error at `DList`; right |
  | `type T = \| A of ref<option<U>> \| B of T`, `type U = { t: T }` | both |
  | the circle of `A` and `B` in an inline module; `Node` in a typed line | as in a file |
  | a type of the user's own called `ref`, if the resolver allows one: `type R = { r: ref<option<R>> }` | right: that is no `ref` |
  | `type Loop = { self: Tools.Cell<Loop> }`, where the module `Tools` has an error in `Cell` | `a 'Loop' may reach itself through 'self', since nothing is known about 'Tools.Cell'`, hint `correct the module 'Tools' first`; no message with `gc type Loop` |
  | 5,000 types in a row, in a circle, and 300 that each mention all | as today's test "a long chain and a dense net of types" |

  `Signatures_test.cpp`: `gc type Node = …` is written with its mark and read back; `ModuleType::isCollected` is set.
- [ ] **Step 3: Run test `test-endo-frontend`.** Expected: FAIL.
- [ ] **Step 4: Implement.** `RecursiveTypes` moves to `TypeCircles`; the only difference between the two questions is
  which place is the start: the argument of a `FunctionType`, or the argument of `ref`, own or imported
  (`typedtree::RefType`). The `ref` is found by what the name resolves to, never by the word. For `RefContent`, a
  function type is not entered, and the body of a named type is walked like any other (A11): to treat it as a type of
  the language, which "holds what it is given", would miss the circle. An imported type without `ModuleType::parts`
  puts its parameters under the start (A12). A type is on a circle if a mention at such a place leads to a type of the
  same circle; then *all* records and unions of that circle need the mark. `through` is that of the first mention in
  the type that stays in the circle. `checkRecursiveTypes` keeps its messages word for word.
- [ ] **Step 5: Run tests `test-endo-frontend`, `test-endo-format` and `test-endo-ide`, then
  `ctest --preset clang-debug -R '^endo-test-strict'`.** Expected: PASS. The only declared type with a `ref` in the
  corpus, `Account`, needs no mark. In C++ tests, `Node` in `Endings_test.cpp:226` gets one.
- [ ] **Step 6: Commit** `feat(frontend): a type that can reach itself through a ref is marked with gc`.

### Task 3: Constants that are not a number

**Files:**
- Create: `src/frontend/check/RuleConstantFloats.cpp`, `tests-strict/errors/constant_not_a_number.endo`,
  `tests-strict/stdlib/parse_f64_nan.endo`
- Modify: `src/frontend/check/{RuleParts.hpp,Rules.cpp,Rules_test.cpp}`, `src/frontend/CMakeLists.txt`,
  `src/runtime/natives/{Text.cpp,Text_test.cpp}` (**with the engine's yes**), the comment at `parseF64` in
  `src/runtime/library/Natives.endoi`, `tests-strict/lists/list_sort_nan.endo`,
  `tests-strict/arithmetic/max_min_abs.endo`, `docs/strict/language/{type-system,standard-library}.md`

**Interfaces:**
- Produces: `void checkConstantFloats(RuleInput const& input, Reports& reports);`, a row in `Rules`.

- [ ] **Step 1: Write failing tests** in `Rules_test.cpp`. The message is `this is not a number`, the hint `test the
  operands first, as in: if b == 0.0 then … else a / b`, at the innermost expression that gives it:

  | Program | Expected |
  |---|---|
  | `println (0.0 / 0.0)` | 1:10 |
  | `println (1.0 + (0.0 / -0.0))` | 1:17, once |
  | `println (1.0 / 0.0 - 1.0 / 0.0)`, `println (0.0 * (1.0 / 0.0))` | the whole expression |
  | `println (5.0 % 0.0)`, `println ((-1.0) ** 0.5)` | the whole expression |
  | `let x: f32 = 0.0 / 0.0` | at the division |
  | `println (1.0 / 0.0, 1e308 * 10.0)` | right: infinity is a value |
  | `let zero = 0.0` and `println (zero / zero)` | right (A9) |
  | `println (0 / 0)` | right for this rule: whole numbers have their mark |

  In `Text_test.cpp`: `"nan"` moves from the `isnan` line into the rows with the error `not a number`; `"inf"` and
  `"-inf"` stay. In `tests-strict/stdlib`, a file `parse_f64_nan.endo`: `println (parseF64 "nan", parseF64 "inf")`
  gives `(Error "not a number", Ok inf)`.
- [ ] **Step 2: Run tests `test-endo-frontend` and the one with `Text_test.cpp`.** Expected: FAIL.
- [ ] **Step 3: Implement.** Compute with `floatOf()` and `double`; for `f32`, round after each step. `%` is
  `std::fmod`, `**` is `std::pow`, as in `FloatFunctions.cpp`. Only expressions that `typeOfNode` calls `f32` or
  `f64`. In `parseF64()`, the two lines for `nan` go. In the two tests that need not-a-number for `sort`, `max` and
  `min`, write `let zero = 0.0` and `let nan = zero / zero`; they stay as they are otherwise until Task 8.
- [ ] **Step 4: Run both tests, then `ctest --preset clang-debug -R '^endo-test-strict'`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): a constant that is not a number is an error, and parseF64 gives none`. If
  the engine's session has not agreed yet, commit without `src/runtime/natives` and the new `.endo` file, and hand it
  those lines.

### Task 4: The effect `gc`

**Files:**
- Modify: `src/typedtree/{Effects.hpp,Effects.cpp,Effects_test.cpp}`,
  `src/frontend/check/{EffectScheme.hpp,FileEffects.hpp,EffectMessages.cpp,EffectWalk.hpp,EffectWalkCall.cpp,
  EffectWalkCommand_test.cpp,EffectInference_test.cpp,EffectRules_test.cpp}`, `src/ide/Words.cpp`; create
  `tests-strict/types/gc_effect.endo`. The page `effects.md` follows in Task 7, since 1.2 makes it last

**Interfaces:**
- Consumes: `TypeDecl::collected`, `ModuleType::isCollected` (Task 2).
- Produces: `Effect::Gc`, name `gc`, last in `EffectInfos`, implied by nothing; `CauseKind::Collected`;
  `NotKnownEffects = { Process, State, Gc }`. This changes D22 and the text of Task 13 in plan 1.2, which says so.

- [ ] **Step 1: Write failing tests.**
  - `Effects_test.cpp`: `effectNamed("gc")`; `withImplied({ Process })` has neither `State` nor `Gc`;
    `toString({ Process, State, Gc })` is `process, state, gc`.
  - `EffectInference_test.cpp`, after `gc type Node = { name: str; next: ref<option<Node>> }` and
    `gc type Chain = | Link of ref<Chain> | End`:

    | Program | Expected |
    |---|---|
    | `let mk (r: ref<option<Node>>) = { name = "a"; next = r }` | `mk`: `gc` |
    | `let named (n: Node) = { n with name = "b" }` | `named`: `gc` |
    | `let link (r: ref<Chain>) = Link r`; `let make = Link` | `gc` each |
    | `let last () = End`; `let nameOf (n: Node) = n.name` | `none` each |
    | `let all (rs: list<ref<Chain>>) = map Link rs` | `gc` |
    | a type `Tools.Node` with the mark, built here | `gc` |

  - `EffectRules_test.cpp`: `uses process, state` with `mk` in it is an error with the line `uses process, state, gc`
    to paste; the message says `it builds a 'Node'`.
- [ ] **Step 2: Run tests `test-endo-typedtree` and `test-endo-frontend`.** Expected: FAIL.
- [ ] **Step 3: Implement.** Count it in `visit(Record)`, `visit(Update)` and `useCase()`; a case used as a function
  has it at its arrow, one without parts has none. Rows that expect `process, state` for what is not known get `gc`:
  look at each, since a changed row must be one of those.
- [ ] **Step 4: Run both tests and `ctest --preset clang-debug -R '^endo-test-strict'`.** Expected: PASS, with no
  program of the corpus changed. A program for which something is *not known* would show here.
- [ ] **Step 5: Commit** `feat(frontend): the effect gc, for values that need a collector`.

### Task 5: Holding counts as using

**Files:**
- Modify: `src/frontend/check/{EffectGraph.hpp,EffectGraph.cpp,EffectGraph_test.cpp,EffectWalk.hpp,EffectWalk.cpp,
  EffectWalkCall.cpp,EffectWalkState.cpp,EffectWalkState_test.cpp,EffectRules.cpp,EffectRules_test.cpp}`; create
  `tests-strict/errors/lazy_holds_a_ref.endo`

**Interfaces:**
- Produces: `EffectEdgeKind::Hold` ("something is kept: only `state` and what is not known pass", A7);
  `EffectWalk::hold(syntax::NodeId node, Target const& target, SourceRange range)`, called by `use()` for a name from
  outside of the body at hand; `SharedName::home`, the number of bodies around its definition.

**The rule.** A body (of a `fun`, a placeholder, a local or top-level function, the `get` and `set` of a property, a
`lazy` or `seq`) *holds* each name in it that is defined outside of it, also at the top level or in another module. If
the type of the name holds a `ref` (`holdsRef`), the body has `state`. If the name is a function, or holds some, each
arrow in its shape goes into the body as `Hold`. A partial application holds its arguments in the same way: each arrow
that is left gets them. A name with a `Cell` (D9) keeps its way: it is a use of the cell, so it is `state` only if the
cell leaves its home.

- [ ] **Step 1: Write failing tests** in `EffectWalkState_test.cpp`, with
  `type Account = { owner: str; balance: ref<i64> }`:

  | Program | Expected |
  |---|---|
  | `let f (r: ref<i64>) = fun () -> snd (r, 1)` | `f`: `none; state` |
  | `let f (a: Account) = fun () -> a.owner` | `f`: `none; state` |
  | `let show (a: Account) = [1; 2] \|> each (fun i -> println (i, a.owner))` | `show`: `console, state`. Intended: the lambda holds `a` |
  | `let show (a: Account) = println a.owner` | `show`: `console` |
  | `let acct = { owner = "a"; balance = ref 1 }`, `let show () = acct.owner` | `show`: `state` |
  | the same `acct`, `let Owner with get () = acct.owner and set (v: str) = ignore (acct, v)` | `get` and `set`: `state` each |
  | `let f (r: ref<i64>) = lazy (snd (r, 1))` | 1:23 `Lazy`, reason `Ref`, what `r` |
  | the same with `seq { yield (snd (r, 1)) }` | `Seq`, the same |
  | `let bump (r: ref<i64>) (n: i64) = r <- n`, `let f r = bump r` | `f`: `none; state` |
  | `let second (r: ref<i64>) (a: str) (b: str) = b`, `let f r = second r` | `f`: `none; state; state` |
  | `let f (g: unit -> i64 uses state) = fun () -> snd (g, 1)` | `none; state; state` (the second is the arrow of `g`) |
  | `let f (g: unit -> i64 uses state) = lazy (snd (g, 1))` | `Lazy given state allowed none` |
  | `let f (g: unit -> i64) = fun () -> snd (g, 1)` | `none; + 0; + 0` |
  | `let f (g: unit -> i64) = lazy (snd (g, 1))` | `Lazy`, reason `Parameter`, what `g`: its type has to state its effects |
  | `let f () = fun () -> snd (println, 1)` | `none; none` (A7) |
  | every row of "a ref that stays in its function is no effect" | unchanged |
  | `let f () = (let n = ref 0 in [1] \|> each (fun x -> ignore (n, x)))` | `state`, as today: the ref itself is mentioned (D9) |
  | a `lazy` that holds a name of another module whose type holds a `ref` | `Lazy`, what the name |

  `EffectGraph_test.cpp`: a `Hold` edge passes `State` and an unknown, and not `Console`; in a chain and in a circle.
- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: FAIL.
- [ ] **Step 3: Implement.** A partial application gets new arrows, as `useBuiltin()` makes one, since those of a
  local function are shared by all its uses. The text for a `lazy` stays
  `a 'lazy' has to be pure, but this uses the ref 'r'`; for a record it names the record. Where a parameter is only
  kept, `this calls 'g'` becomes `this keeps 'g'`.
- [ ] **Step 4: Run test `test-endo-frontend`, then `endo check --fix` over a copy of the corpus.** Expected: PASS;
  report each file that changes. Only programs that hold a `ref` may, at most a handful. Convert them in this commit.
- [ ] **Step 5: Run `ctest --preset clang-debug -R '^endo-test-strict'`.** Expected: PASS.
- [ ] **Step 6: Commit** `feat(frontend): a function that holds a ref has the effect state`.

### Task 6: The limit `crosses`

**Files:**
- Modify: `src/frontend/check/{EffectScheme.hpp,FileEffects.hpp,EffectWalk.hpp,EffectWalk.cpp,EffectWalkCall.cpp,
  EffectWalkState.cpp,EffectWalkText.cpp,EffectWalkState_test.cpp,EffectRules.cpp,EffectRules_test.cpp,Modules.cpp,
  Scheme.cpp,Signatures_test.cpp,TestEffects.hpp}`; create `tests-strict/errors/hidden_ref.endo`

**Interfaces:**
- Consumes: Task 5's `hold()`; the machinery of `EffectScheme::shown` (D21).
- Produces: `std::optional<std::vector<uint32_t>> EffectScheme::kept`, built like `shown`: the type variables whose
  values a `lazy`, a `seq` or a function that leaves the body holds; nothing means that all count. For the functions
  of the catalogue it is the empty list, as `shown` is in `useBuiltin()`. `EffectMismatch::Kind::Kept`.

**The rule.** `kept` gets a variable if a `lazy` or `seq` holds a value whose type contains it, outside of a function
type; or if a function does, and `leavesHome()` says that it leaves the body. It is carried on from function to
function like `shown`. At a use, what stands for a kept variable may hold no `ref` and no function with `state`.

- [ ] **Step 1: Write failing tests** in `EffectWalkState_test.cpp`; `r: ref<i64>`:

  | Program | Expected |
  |---|---|
  | `let hide x (wrap: lazy<i64> -> 'b): 'b = wrap (lazy (snd (x, 1)))`, `hide r (fun l -> l)` | `Kept taker hide what r` |
  | `type Box = { get: lazy<i64> }`, `let box x = { get = lazy (snd (x, 1)) }`, `box r` | `Kept taker box what r` |
  | `let later x = fun () -> x`, `later r` | `Kept` |
  | `let count xs = lazy (length xs)`, `count [r]` | `Kept taker count` |
  | `let twice x = later x`, `twice r` | `Kept taker twice what r` |
  | `let once x = seq { yield (snd (x, 1)) }`, `once r` | `Kept taker once what r` |
  | `let pair a b = (a, b)`, `let keep x = pair x`, `keep r` | `Kept taker keep what r`: a partial application leaves |
  | `let later x = fun () -> x`, `later (fun () -> r <- 1)` | `Kept`: a function with `state` |
  | `Tools.later r`, with and without known effects of `Tools` | `Kept` each |
  | `let all x ys = map (fun y -> (x, y)) ys`, `all r [1]` | right: the function does not leave |
  | `let compose f g = fun x -> g (f x)`, with functions without effects | right |
  | `later 1`, `later [1]`, `later println` | right |
  | no function of the library keeps one | a loop over `embeddedLibraryFiles()` |

  `EffectRules_test.cpp`: `'later' keeps this in a function that it gives out, so it cannot hold a ref`, for a `lazy`
  `'hide' keeps this in a 'lazy', so it cannot hold a ref`, hint for a ref `give it the content: r.value`.
  `Signatures_test.cpp`: `val later<'a: crosses> : (x: 'a) -> unit -> 'a`; with `refFree` as well, only `crosses` is
  written; with `functionFree`, `<'a: (functionFree, crosses)>`; with `comparable`, `ordered` or a number limit only
  that one, since such values hold neither refs nor functions.
- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: FAIL.
- [ ] **Step 3: Implement.** What a function holds of such a type gets a `Cell` of its own kind, so that
  `leavesHome()` answers for it; where a local `ref` would be shared, it puts its variables into `kept`. At a use, the
  arrows in what stands for the variable flow into a fixed set that allows everything but `state`.
- [ ] **Step 4: Run test `test-endo-frontend` and `ctest --preset clang-debug -R '^endo-test-strict'`.** Expected:
  PASS, no program of the corpus changed.
- [ ] **Step 5: Commit** `feat(frontend): a generic function cannot hide a ref in what it gives out`.

### Task 7: The page on trust, and everything once

**Files:**
- Create: `docs/strict/language/trust.md`, `tests-strict/docs/hole_*.endo`, one for each hole that a program can show
- Modify: `docs/strict/language/{index,memory-model,check}.md`; `effects.md` there (the effect `gc`; holding counts as
  using, with the lambda that only reads `a.owner` and gives its function `state`; `crosses`; each with an example);
  `mkdocs.yml` if the pages are published by then, `ROADMAP-Language.md`, the design (state of E1 to E8)

- [ ] **Step 1: Look at each statement** of the lists below in the code of that day; leave out what is closed. Every
  hole that a program can show gets one: it runs or passes today, and whoever closes the hole has to change the page.
- [ ] **Step 2: Write the page,** in plain words, no longer than two screens for each part:
  - **What is trusted:** the checker, the code generator, Isoline and the compiler that built endo; the machine code
    of the runtime module and library inside of endo; the effects that `Natives.endoi` and the table of built-in
    commands state, which nobody proves; the operating system. The library written in Endo is checked like any
    program.
  - **What is checked when a program runs,** and stops it: whole numbers, divisions, indices, conversions.
  - **What `endo check` lists** so that it can be looked at: `assume`, `let manual`, `process`, measures that wait for
    a proof.
  - **Known holes:** an accepted measure can be wrong, so a program without `diverge` may run forever; a file that a
    function keeps or closes that takes it as an argument, or that a local function gives out; `let manual` is not
    checked; a `result` that only seems to be looked at; `f64` can still be not-a-number (until Task 8); if the page
    comes before Task 5, a circle without a declared type, for which nothing asks for `gc`: `let f (r:
    ref<option<lazy<i64>>>) = r <- Some (lazy (snd (r, 1)))`; two programs that wait for each other; whatever a
    started program does; stack and memory run out without cleanup.
  - **What is not claimed yet:** contracts and conditions (plan 1.3), limits for effects, owned types and threads.
- [ ] **Step 3: Run everything:** `ctest --preset clang-debug`, the same with `clang-debug-agent`, clang-tidy as CI
  does. Expected: the baseline of the main line plus the new tests.
- [ ] **Step 4: Time:** `endo check` over `tests-strict`, Release, against the state before Task 1. More than 5 %
  slower needs a reason or a fix.
- [ ] **Step 5: Commit** `docs: what is trusted, and which holes are known`.

### Task 8: Floats are checked when a program runs

**Gate:** the engine's session agrees to step 1 in a pull request of its own; it owns step 4. Nothing else waits for
this.

**Files:** `docs/internals/typed-tree.md`, `src/typedtree/{Tree.hpp,Tree.cpp,Marks.cpp,Text*}` with tests,
`src/frontend/check/{LowererOperator.cpp,Lowering_test.cpp}`, `src/runtime/library/Natives.endoi`; the engine's side:
`src/codegen/LoweringNumbers.cpp`, `src/runtime/Values.*`; `tests-strict/arithmetic/`, `docs/strict/language/*.md`,
`trust.md`

**Interfaces:**
- Produces: `MarkKind::NotANumber`, in the text form `notANumber`, for users `the result is not a number`; the next
  version of the tree after that of Task 13 of 1.2.

**Where the mark stands** (a function of the tree alone, so that the validator can demand it): at each float `+ - * /`
that is not itself an operand of `+ - * /` or of a negation of floats; at a float negation in the same place, if its
operand is one of these; at each float `%` and `**`; and at `sum` for floats. A float that comes from the host needs
no mark: the engine checks it where it crosses, also in a record such as `ProcessInfo`.

There is no mark if one side is a number literal `c`, the other side `x` is none of these operations, and the form
cannot make not-a-number out of an `x` that is one:

| Form | No mark if | Why |
|---|---|---|
| `x + c`, `c + x`, `x - c`, `c - x` | always | only two infinities can cancel out, and a literal is finite |
| `x * c`, `c * x` | `c` is not 0 | `0.0 * x` is not-a-number for an infinite `x` |
| `x / c` | `c` is not 0 | `x / 0.0` is not-a-number for `x = 0.0` |
| `c / x` | `c` is not 0 | `0.0 / x` is not-a-number for `x = 0.0`; `c / x` with an infinite `x` is 0 |

Whether `c` is 0 is asked of its **value in its type**, not of the text: `1e-400` is 0 as an `f64`, and `1e-60` as an
`f32`.

- [ ] **Step 1: Write the change of `typed-tree.md`** with this table, the version, and what `==`, `sort`, `max` and
  `min` mean once no `f64` is not-a-number. Get the agreement.
- [ ] **Step 2: Write failing tests:** the validator demands and refuses the mark (`a / b`; `a * b + c` once, at the
  `+`; none at `x + 0.0`, `0.0 - x`, `x * 2.0`, `2.0 * x`, `x / 2.0`, `1.0 / x`, `-x`; one at `x * 0.0`, `0.0 * x`,
  `0.0 / x`, `x / 0.0`, `x * 1e-400`, `x * 1e-60` as `f32`, `2.0 * x * y`; `a / b * 2.0` one, at the `*`; `-(a / b)`
  one, at the `-`; `a % b`; `f32`); the lowering writes it. Programs in `tests-strict/arithmetic/float_*.endo`:
  `zero / zero` stops with the place; `(zero / zero) > 1.0` stops and does not print `false`; `(zero / zero) ** 0.0`
  and `min (zero / zero) 1.0` stop; `inf - inf` stops; `1.0 / zero` prints `inf`; with `big = 1.0 / zero`, the program
  prints `big + 1.0`, `1.0 - big`, `2.0 * big` and `1.0 / big` as `inf`, `-inf`, `inf` and `0.0`, and stops at
  `0.0 * big`; it stops at `0.0 / zero`; `sum [inf; -inf]` stops, with `inf` from `1.0 / zero`.
- [ ] **Step 3: Implement the tree and the front end.** The rows with `nan` in `list_sort_nan.endo` and
  `max_min_abs.endo` go, and so do the sentences on `nan` in `type-system.md`, `standard-library.md` and the page on
  trust. `type-system.md` says that from now on no value can hold not-a-number, until `ieee64` comes with buffers in
  stage (d).
- [ ] **Step 4: The engine** emits one comparison of the result with itself for each mark, and checks crossing floats.
- [ ] **Step 5: Run everything once, and time** a loop of 100 million float additions before and after; report both.
- [ ] **Step 6: Commit** `feat: a floating point number is always a number`.

## Left for later plans

- `own`, `mut` parameters, `closed by`, `Buffer`: stage (b). A function that closes its argument cannot say so before
  that, and such programs do change then.
- That `gc` does not make a function impure matters only for contracts: plan 1.3.
- Writing `crosses` and `lent` in a program: with threads and with `own`.
