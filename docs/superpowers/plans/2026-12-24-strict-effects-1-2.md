# Strict Effects and Endings 1.2 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** `endo check`, the editor and every run reject a program whose signatures hide what it touches, or that may
run forever without saying so, and one analysis decides who closes an open file.

**Architecture:** Three new analyses stand between type inference and the lowering: *endings* (which recursion and
loops end), *effects* (a graph of effect sets over the finished types), and *ownership* (what an arm closes). Type
inference itself does not change. The rules report from the three results, and the lowering only reads the ownership.
The new errors stay off behind one constant until the programs in the repository are converted.

**Tech Stack:** C++23, CMake presets, Catch2, endo-test. No new dependencies.

**Spec:** `docs/superpowers/specs/2026-12-22-strict-verified-language-design.md` ("the spec"), sections "Effects",
"Loops and recursion", "Exported functions", "Mutable state", "`endo check`", "Stages". The plan before this one is
`docs/superpowers/plans/2026-12-22-strict-front-end-1-1.md`.

## Decisions

| # | Decision | Reason |
|---|---|---|
| D1 | Effects are inferred in a **pass of their own behind `infer()`**, not in the `Unifier`. Every `->` in the type of an expression gets a set. A value that flows from one place to another adds "this set is contained in that one", also through lists, records and type arguments; parameters of functions go the other way. The smallest solution counts | Unification makes sets equal, so a pure function would not fit where `uses net` is allowed. |
| D2 | The type of a definition at the top level has, for each `->`, a set and the numbers of **parameters whose effects are added** (`LatentEffects`). At a call, the effects of the argument take the place of the number. **Local definitions are not generalised**: all uses share their sets | The spec's "added at the call", also for `map f`. A local function can use parameters and refs of the one around it, which a number could not say; nothing is lost, since the outer body is the sum of all uses |
| D3 | That a stored or returned `f` must state its effects is an error only where a type is **written**: exported functions, fields, annotations. Private functions and those of scripts are inferred, also if they return `fun x -> g (f x)`. The body of a `lazy` or `seq` is the exception: calling a parameter of unknown effects there is an error in every file | The rule keeps signatures honest. A `lazy<T>` or `seq<T>` has no `->` that could carry the effects of `f` |
| D4 | Callers count the effects that a function **declares**, if it has a `uses` line or is exported. **What is declared comes from the head alone**, also for the library: its set, and the numbers of all parameters that have no `uses` of their own. An exported *value* that holds functions with effects states them in its type; until it does, importers count the inferred ones | One missing word gives one error, not one for each caller. Both catalogues know the library's effects without a look at a body |
| D5 | A **missing or incomplete `uses` line** is an error with the complete line to paste. `endo check --fix` writes it, and the editor offers it. `endo format` never changes effects; the conversion of old files ends with a run of `--fix`. Typed lines declare nothing. When the prompt loads `init.endo` or a sourced file, it is a warning and the file still runs | Safety that is not in the way: a shell must start after an update |
| D6 | A declared effect that nothing uses is a warning in scripts, session files and private functions, never for an exported function | Less permission is better, but an interface may promise more than it needs today |
| D7 | `process` implies every other effect **except `state`**: `uses process, net` is accepted, suggestions write `uses process`, and `uses process, state` needs both words. It covers `diverge` only for what is **called**: a loop or recursion of one's own that is not shown to end is reported unless `diverge` or a `decreases` is written (R170) | A program outside can do anything, but it cannot reach the refs and properties of this one (R153). And it is no excuse for a loop that counts the wrong way |
| D8 | **Completers need no new type.** `Completion.register` keeps its type; its function is a parameter without `uses`, so the effects count for the file that registers it, as in `uses process, state`. There is no limited set for completers | Six of the nine shipped completers have such lines already. A limit such as "no net" guarantees nothing beside `process` |
| D9 | A `ref` is **local** if it is bound by `let r = ref …` and only mentioned as `r.value` and `r <- …`, also in lambdas and local functions, as long as these stay inside: as soon as one that uses it reaches anything else, it counts as `state`. Every other `ref` has `state`, where it is made and where it is used | Short to explain. It can ask for `state` where a finer analysis would not; it never forgets one |
| D10 | A module may have a top-level `let mut`, or `let r = ref <pure value>`. Everything else in its top-level code must be pure and end | It runs once, so "two equal calls give two cells" does not apply |
| D11 | **The border of endings:** shown without a proof is what passes on only a *part* of a list or union. A whole number that shrinks or grows by a literal and that some condition looks at, and every written `decreases`, is *accepted and waits for a proof*. All else has the effect `diverge`. Tasks 5a and 5b have the tables | Nobody gets stuck: what is not recognised can say `decreases …` or `uses diverge`. **A person writes that, never `--fix`** (R169): it would whitewash a loop that counts the wrong way. Only callers of what *declares* `diverge` get it automatically. A counter has to count towards the limit in the condition (R156) |
| D12 | `decreases` no longer keeps a program from running: it leaves the tree's list `notChecked`. Nothing checks it before 1.3, so `endo check` **names each function and loop that waits, with its place**. A `decreases` that names nothing which the call or the loop changes is an error. Conditions (`requires`, `ensures`, `invariant`, `where`, `assert`, `assume`) stay in the list | `Prelude.mergeAll` needs a measure, and the counting form runs without a check as well. The check at run time needs a new mark in the tree. The owner knows; the spec is corrected |
| D13 | The effects of a built-in function stand at its `val` in `Natives.endoi`, those of a library function in its `uses`, those of a **command** in the table `BuiltinCommands`. Checker and engine read the same places | Commands have no `val` |
| D14 | **Ownership is computed once on the source**, not for each copy of a generic local function. A value whose type is a variable belongs to whoever gave it | Top-level generic functions work like that today; local ones differed |
| D15 | `endo check --signatures` writes `Tools.endoi` in the language of `Natives.endoi`, with the names of parameters: `val load : (path: str) -> result<Config, Error> uses fs.read` | A parser for it exists, so a test can read back what was written |
| D16 | **Structured data with a type in files (R38) is not in this plan.** The error that says "only at the prompt" stays | It needs a new native that gives a JSON value, and code made from a type. Both are independent of effects and belong to a plan agreed with the engine |
| D17 | **Version 5 of the tree comes last, after the switch.** It has effects on functions and `main`, not inside function types; the engine's side agrees | Types are equal exactly if their ids are. Effects in them would make equal types differ. Before that, `CheckResult::effects` and `PromptPart::effects` give the engine the sets it needs to refuse a program |
| D18 | **Room for limits, nothing built.** A later `uses fs.write "~/.cache/x", net "api.github.com"` puts the limit *beside* the set, never into its bits: a list in `syntax::Effect` and in `LatentEffects`, where no entry means no limit. "Contained in" then compares the sets first and the limits second. The text form in `uses` and `.endoi` takes a string behind a name, which is a syntax error today | A direction of the owner, with a design of its own. So a fix never writes a `uses` list anew: it keeps the text of the effects that stay, adds and removes names |
| D19 | **Ownership is about values that have to be finished**, not about files. The kind of value is data: today each type `closed by f`. Lending, giving on and finishing are the notions; no name in the code and no fixed text says "file" or "handle" | Buffers, locks and transactions come later in the same analysis |
| D20 | **A fix never widens a promise** (R167). Automatic: a missing line of a script, a missing `uses` at an exported function, a name more in the own `uses` line. Only a hint: `uses none`, the limits of parameters, fields and written types | What somebody has promised is changed by a person |
| D21 | A function that makes a **text of a value of type `'a`**, itself or through another one, cannot get a type that holds a `ref` for `'a` (R164). It is found from the body, reported at the call, and written `'a: refFree` in a signature. With a known type, `println r` is allowed and has `state`; so has whatever changes with each command, such as `Prompt.lastExitCode` (R168) | The text reads the ref, and the type of the function could not say so |
| D22 | What the inference **does not know** counts as `process, state` or is an error, never as nothing (R161). From stage (a) of the ownership design on, `gc` belongs to it as well: what is not known counts as `process, state, gc`, since `process` implies neither of the other two | A lost effect is the one mistake that nobody would notice |

## Global Constraints

- Tasks 1, 4a to 4c, 5a and 5b begin on `fd52dfc3`. Task 2 begins on the commit that joins the prompt front end with
  it, since both change `checkRules`, `lower`, `RuleInput` and `Lowerer.hpp`; all behind it build on that. **Nothing
  here may hold up the switch.**
- Off limits: `src/CoreVM/`, `src/endo-language/codegen/`, `CompileToIR.*`, `CompileToWasm.*`, `wasm_bridge.cpp`, and
  how `src/shell` runs programs. `src/frontend` and `src/typedtree` never link CoreVM. `src/codegen` and `src/runtime`
  (apart from `library/`) belong to the engine.
- **Every task leaves a working main line.** Until Task 11, `DefaultEffectChecks` is `EffectChecks::Off`: no program
  gets a new error or warning about effects or endings, and nothing of these passes runs for it. Tests, `--fix` and
  `--signatures` use `EffectChecks::On`.
- The effects, in this order everywhere: `console`, `fs.read`, `fs.write`, `net`, `process`, `env`, `clock`, `random`,
  `state`, `diverge`.
  Stage (a) of the ownership design adds `gc` at the end; the ten keep their order.
- `AGENT.md` applies: `std::expected`, no C-style loops, Doxygen on public declarations, `CamelCase` constants without
  `k`, no `NOLINT`, warnings are errors, dependencies through constructors, **tables instead of repeated branches**,
  `clang-format`.
- No analysis may recurse over the length of a program or a list; the depth of expressions is limited to 256 by the
  parser.
- Not in this plan: contracts, conditions, value parameters, lemmas, marks of 1.3, Z3.
- Every commit message ends with `Signed-off-by: Christian Parpart <christian@parpart.family>`.
- **Lean gates.** A task builds and tests what it changes; Tasks 11 and 12 run everything.

"Run test X" means
`cmake --build --preset clang-debug --target X && ctest --preset clang-debug -R '^X$' --output-on-failure`. While
working on one part, run the binary with the name of the test case. On a Mac:
`export PATH=/opt/homebrew/opt/llvm@23/bin:$PATH` and `cmake --preset clang-debug -DENABLE_CLANG_TIDY=OFF`.

## Review Focus

1. **A function that takes a detour:** through a list, a record, `id`, a type argument, `map (map f)`, `>>` or a
   partial application. Its effects must arrive at the call. A lost effect is the one mistake that nobody would
   notice. Tasks 4a to 4c, and a coarse check of the whole corpus in Task 11.
2. **One mistake, one error:** a helper without `uses net` that thirty functions call. Task 6.
3. **An old `init.endo` without a `uses` line** at the first start after the update: the shell starts, everything in
   the file runs, one warning. Task 8.
4. **`--fix` on real files:** a `#!` line, CRLF, a byte order mark, no line break at the end, comments above the first
   statement, a file that cannot be written, a second run that changes nothing. Task 7.
5. **Generated code:** 2,000 functions that call each other in a row, a group of 200 with `and`, a type with many
   thousand `->`. The time grows with the size, and nothing overflows. Tasks 4a, 5a and 5b.

## Order

Each task lists its files; a file has one owner in each step.

| Step | Tasks side by side | They need |
|---|---|---|
| A | 1 | `fd52dfc3` |
| B | 4a · 5a · 2 | 4a and 5a need 1; 2 needs the commit that joins the prompt front end |
| C | 4b · 4c · 5b · 3 | 4b and 4c need 4a; 5b needs 5a; 3 needs 2 |
| D | 6 | 2, 4b, 4c, 5b |
| E | 7 · 10 | 6 |
| F | 8 · 9 | 9 needs 7; 8 needs the line that joins 2 with 6 |
| G | 10b | 2 (`LoweringNames.hpp`), the switch, and the engine's agreement; may run beside 7 to 10 |
| H | 11 | 2, 3, 7, 8, 9, 10, **10b** and their repair rounds; the gates stand in the task |
| I | 12 | all before |
| J | 13 | the switch, and the engine's agreement |

New source files go into the `CMakeLists.txt` of their folder; whoever merges second keeps both additions.

---

## State

**Tasks 1 to 7 and 9 are built** (`effects/task-2`, `effects/fix-6`, and `effects/fix-7` with the round for Task 9
behind it). Their text below is what they were asked for. Where it differs from the code, the code, its tests and D7,
D11, D20 to D22 count; the reports `effects-task-*-report.md` and `effects-fix-*-report.md` list the differences. What
the tasks from 8 on build on:

| What | Where, as built |
|---|---|
| Results of the analyses | `check/FileEffects.hpp`: `Endings` (also `straight`), `EndingOf` (also `circle`, `measure`), `EffectsOfFile` (also `notKnown`), `EffectMismatch` (also `reason`, `Kind::TooLarge`, `Kind::Text`); `TypedFile::endings`, `TypedFile::effects` |
| The three steps | `Checker::examineEffects`: `findEndings`, `inferEffects`, `checkEffects(input, effects, endings, place, ImportedModules, reports)` |
| Checking one file | `checkFile()` and `checkModuleFile()` in `check/ModuleCheck.hpp` give `CheckedFile { typed, ownership }`; `checkRules()` returns `Ownership`, `lower()` takes it as second parameter. This replaces `Checker::runSteps`, which the effects line still has |
| Who finishes a value | `ownership.findArm(arm.pattern->id)`: null, or `finishes` with `kind->finishedBy` |
| Names the lowering calls | `CalledFunctions` in `check/LoweringNames.hpp`; another name does not compile |
| Fixes | `Diagnostic::fix`, `applyFixes(source, diagnostics)`; a second pass can be needed, `--fix` repeats up to ten times (`src/shell/CheckFixes.*`) |
| Writing types | `toString(Scheme, EffectScheme, names)`, `declarationOf(name, scheme, effects, names)` in `check/EffectScheme.hpp` |
| What waits | `CheckResult::{waiting, notSupported, unlimitedEffects, effects}`, `findClauses`, `findWaiting` in `check/NotChecked.hpp`. `findNotChecked` is gone; the prompt front end still calls it (Task 8) |
| Texts | `this script uses …`, `this file uses …` in session files, `the top-level code of a module …` |

### Task 1: Effect sets, and the effects of everything built in

**Files:**
- Create: `src/typedtree/{EnumSet.hpp,Effects.hpp,Effects.cpp,Effects_test.cpp}`,
  `src/frontend/check/{EffectScheme.hpp,EffectScheme.cpp,EffectScheme_test.cpp,Endings.hpp}`,
  `src/frontend/testdata/native-effects.txt`
- Modify: `src/frontend/check/Unifier.hpp` (its `EnumSet` moves to the new header),
  `src/frontend/catalogue/{Catalogue.hpp,Catalogue.cpp,Catalogue_test.cpp,BuiltinCommands.hpp}`, the comment at the
  top of `src/runtime/library/Natives.endoi`, `src/shell/builtins/BuiltinCommands_test.cpp`

**Interfaces:**
- Produces, in `endo::typedtree`:

  ```cpp
  enum class Effect : uint8_t { Console, FsRead, FsWrite, Net, Process, Env, Clock, Random, State, Diverge };
  using EffectSet = EnumSet<Effect>;                       // EnumSet gets operator- and isSubsetOf()
  struct EffectInfo { Effect effect {}; std::string_view name; };
  inline constexpr std::array<EffectInfo, 10> EffectInfos; // in the order of the Global Constraints
  [[nodiscard]] std::optional<Effect> effectNamed(std::string_view name) noexcept;
  [[nodiscard]] EffectSet withImplied(EffectSet effects) noexcept;   // with Process: all but State
  [[nodiscard]] EffectSet shortest(EffectSet effects) noexcept;      // with Process: only that, and State
  [[nodiscard]] std::string toString(EffectSet effects);             // "console, fs.read"; "none"
  ```

  and in `endo::frontend`:

  ```cpp
  /// What happens when one `->` of a type is passed.
  struct LatentEffects
  {
      typedtree::EffectSet own;             ///< Its effects.
      std::vector<uint32_t> ofParameters;   ///< And those of these parameters of the function, ascending.
      bool operator==(LatentEffects const&) const = default;
  };
  /// The effects of a type: one entry for each `->` in it as it is written out. An arrow stands in front of those in
  /// its parameter, and these in front of those in its result. Without entries, no arrow has an effect.
  struct EffectScheme
  {
      std::vector<LatentEffects> arrows;
      bool operator==(EffectScheme const&) const = default;
  };
  /// `(path: str) -> result<i64, str> uses fs.read`; without names of parameters, they are left out.
  [[nodiscard]] std::string toString(Scheme const& scheme, EffectScheme const& effects,
                                     std::span<std::string const> parameterNames = {});

  // Endings.hpp: only these types; Tasks 5a and 5b fill them, and Task 4a reads them.
  enum class Ending : uint8_t
  {
      Shown,          ///< It ends.
      WaitsForProof,  ///< It has a measure, found or written, that only a proof can confirm.
      NotShown,       ///< Nothing says that it ends: it has the effect `diverge`.
  };
  struct EndingOf
  {
      Ending ending {};
      SourceRange range;    ///< The call that decides, or the `while`.
      std::string measure;  ///< With NotShown: what a `decreases` could name, as `b` for `gcd b (a % b)`; else empty.
  };
  struct Endings
  {
      std::unordered_map<syntax::NodeId, EndingOf> functions; ///< Each function that calls itself, at its NamePattern.
      std::unordered_map<syntax::NodeId, EndingOf> loops;     ///< Each `while`, at its statement.
  };
  ```

  `CatalogueFunction` gets `EffectScheme effects`, `BuiltinCommand` gets `typedtree::EffectSet effects`.

**How a written type becomes an `EffectScheme`.** For a definition with `n` parameters, its `uses` stands at arrow
`n`, and the arrows before it have nothing, since fewer arguments run nothing. A parameter whose own type is a
function type *without* `uses` has its number at its outermost arrows: `ofParameters = {i}`. Everywhere else a missing
`uses` means no effects, also in a parameter of a parameter, in `list<unit -> unit>`, and in a type that is only
named. A written `a -> b -> c uses E` that is no definition has `E` at each of its arrows, because the first call may
already do something. `uses none` is the empty set. A `val` with a function type counts as a definition.

**A definition that declares its effects** (a native, a library function written in Endo, an exported function, one
with a `uses` line) has at arrow `n` the written set *and the numbers of all parameters written as a function type
without `uses`*. Its body is only compared with that (Task 6), the numbers too. Where the head of a function outside
of the library leaves types out, only the set at arrow `n` comes from the `uses` line: a parameter without a written
type counts like one written without `uses`, with its number at the arrows it provides and at arrow `n`; a result
without a written type is inferred (Task 4a). Only a definition that declares nothing gets arrow `n` from its body
(Task 4a). So `Catalogue::builtIn()` and the checked library have the same, final schemes; no pass over the library
runs at a start, and nothing is embedded.

- [ ] **Step 1: Write failing tests.**
  - `Effects_test.cpp`: names both ways for all ten; `effectNamed("fs")` is nothing; `withImplied({Process})` has all
    but `State`; `shortest({Process, Net})` is `{Process}`, `shortest({Process, Net, State})` is `{Process, State}`;
    `toString({FsRead, Console})` is `console, fs.read`.
  - `EffectScheme_test.cpp`, from `val` lines through `Catalogue::load`:

    | `val` | `arrows` (own; ofParameters) |
    |---|---|
    | `f : str -> str -> unit uses env` | (∅), (env) |
    | `f : (unit -> 'a) -> i64 uses clock` | (clock; 0), (∅; 0) |
    | `f : i64 -> (str -> str) -> i64 uses net` | (∅), (net; 1), (∅; 1) |
    | `f : (str -> str uses none) -> unit` | (∅), (∅) |
    | `f : list<unit -> unit> -> unit` | (∅), (∅) |

    `let map (convert: 'a -> 'b) (xs: list<'a>): list<'b> = …` in a library file gives (∅), (∅; 0), (∅; 0): arrow 1,
    that of `convert`, arrow 2. `toString` gives each line back without `val f : `.
  - `Catalogue_test.cpp`: `val f : unit -> unit uses disk` gives `unknown effect 'disk'`. A test writes one line for
    each function of `Natives.endoi`, `name: effects`, and compares with `native-effects.txt`: whoever adds a `val`
    without thinking of its effects sees `name: none` in the difference. Every function that gives a new value of a
    type `closed by f` has the effects of `f`; a native that keeps a function (`Completion.register`,
    `Prompt.setFunction`) has `state`.
  - `BuiltinCommands_test.cpp`: a table of all commands with these effects, so that a new one cannot be forgotten:

    | Effects | Commands |
    |---|---|
    | none | `basename` `dirname` `echo` `exit` `tr` |
    | `console` | `clip` `read` `set-user-var` |
    | `fs.read` | `cat` `cut` `grep` `head` `ls` `realpath` `sort` `uniq` `wc` |
    | `fs.read, clock` | `find`, whose `-mtime` compares with now |
    | `fs.read, diverge` | `tail`, whose `-f` runs until it is stopped |
    | `fs.read, env` | `which` |
    | `fs.read, fs.write, env` | `history` |
    | `fs.write` | `ln` `mkdir` `tee` `touch` |
    | `fs.write, env, random` | `mktemp` |
    | `console, fs.write` | `rm`, which can ask on the terminal |
    | `console, fs.read, fs.write` | `cp` `mv`, the same |
    | `process` | `kill` `pkill` `timeout` |
    | `process, state` | `.` `bg` `dirconfig` `fg` `jobs` `source` `source-env` `wait`, which change the session |
    | `env` | `cd` `export` `hostname` `nproc` `pgrep` `pidof` `ps` `pwd` `set` `uname` `unset` `whoami` |
    | `clock` | `cal` `date` `sleep` |
    | `state` | `bind` |

    `fetch` in `Natives.endoi` gets `random` too, since it can make up the name of a file. That a command *prints* is
    not in the table: Task 4b adds `console` where the pipeline prints.
- [ ] **Step 2: Run tests `test-endo-typedtree` and `test-endo-frontend`.** Expected: do not build.
- [ ] **Step 3: Implement.** `Catalogue.cpp:46` loses its own list of names. `BuiltinCommand::effects` has no default,
  so that a row without it does not compile (warnings are errors). In `Natives.endoi`, say in the head comment that
  `uses` is the only source of these effects, for the checker and the engine, that a missing `uses` means none, and
  that a parameter without `uses` takes any function, whose effects count for the caller, also if the native keeps it,
  as `Completion.register` does.
- [ ] **Step 4: Run the tests, and `test-endo-shell`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): effects of built-in functions and commands`.

### Task 2: One analysis of who finishes a value, with today's behaviour

**Files:**
- Create:
  `src/frontend/check/{Ownership.hpp,Ownership.cpp,OwnershipArms.cpp,OwnershipWarnings.cpp,Ownership_test.cpp,LoweringNames.hpp}`
- Modify:
  `src/frontend/check/{Lowerer.hpp,Lowerer.cpp,LowererBlock.cpp,LowererWrapped.cpp,Lowering.hpp,Lowering.cpp,RuleClosedResults.cpp,RuleYields.cpp,Rules.*,RuleParts.hpp,Checker.cpp,Library.cpp}`,
  `src/frontend/catalogue/{Catalogue.hpp,Catalogue.cpp}`, the uses of `callBuiltin("…")` in the other `Lowerer*.cpp`,
  `src/frontend/prompt/PromptCheck.cpp` if it is there
- Delete: `src/frontend/check/LowererHandles.cpp` (moves), and in `LowererBlock.cpp` `endOf` to `ownerOf` (lines 119
  to 430 at `fd52dfc3`)
- Rename: `LoweringHandles_test.cpp` becomes `OwnershipWarnings_test.cpp`

**Interfaces:**
- Produces:

  ```cpp
  /// A kind of value that has an owner, who has to finish it.
  struct OwnedKind
  {
      std::string finishedBy;       ///< The function that finishes one, as in `closed by File.close`.
      std::string_view verb;        ///< For messages: "close".
      std::string_view participle;  ///< "closed".
  };
  /// Knows the kinds. Today: each type of the catalogue that is `closed by` a function. A later kind is another entry.
  /// The catalogue has it, as `Catalogue::ownedKinds()`, since it outlives every result.
  class OwnedKinds
  {
    public:
      /// @return The kind of the values of a type; null if nobody has to finish them.
      [[nodiscard]] OwnedKind const* find(typedtree::Type const& type) const;
  };
  /// A value that an arm finishes at its end.
  struct FinishedValue
  {
      OwnedKind const* kind {};              ///< Never null; belongs to the catalogue.
      std::vector<typedtree::LocalId> names; ///< The names of the source for it, one for each alternative; never empty.
  };
  /// What happens at the end of an arm.
  struct ArmEnd
  {
      std::vector<FinishedValue> finishes;   ///< In the order in which the pattern binds them.
      std::set<typedtree::LocalId> givenOn;  ///< The names of new values that the body gives on instead.
  };
  /// Who finishes the values that have to be finished.
  struct Ownership
  {
      std::unordered_map<syntax::NodeId, ArmEnd> arms; ///< By the pattern of the arm; only arms with something to say.
  };
  /// Finds it out, and reports what is wrong or suspicious.
  [[nodiscard]] Ownership findOwnership(RuleInput const& input, Reports& reports);
  ```

  `checkRules(file, catalogue, imported, diagnostics, part)` returns the `Ownership`;
  `lower(file, ownership, catalogue, imported, diagnostics, part)` reports nothing about owners any more. Both keep
  the `SessionPart const* part = nullptr` of the prompt front end.

- [ ] **Step 1: Write failing tests** in `Ownership_test.cpp`: `finishes` and `givenOn` for the arms of ten programs
  taken from `LoweringData_test.cpp` and `Rules_test.cpp` (a new file, one from a name, an alternative, `as`, a tuple
  of both, `Ok f -> Ok f`), and that `Checker::examine()` reports `'file' is closed at the end of this arm` and
  `& echo {1..99999}` (too many words) as `check()` does.
- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: FAIL.
- [ ] **Step 3: Move the analysis.** It works on `TypedFile` only: `canHoldClosable` becomes a use of `HeldTypes` with
  the rule for type variables from D14, and closing functions come from the catalogue (`mustBeClosed`). The lowering
  maps `FinishedValue::names` to its own locals and finds the closing function from the type. `areWordsCorrect` runs
  in `runSteps`, so that `examine()` has its errors too. `RuleYields` asks whether `finishes` is empty instead of the
  pattern (point 23). Messages and hints stay word for word, with "close" and "closed" taken from the kind. D19 binds
  new names only: `mustBeClosed`, `ClosedResults.*` and `RuleClosedResults.cpp` keep theirs.
- [ ] **Step 4: Clean the seam.** `LoweringNames.hpp` has one table of all functions of the library that the lowering
  calls (`concat`, `append`, `reverse`, `toText`, `charRange`, `print`, `Env.set`, `Prompt.get`, `Prompt.set`,
  `Prompt.setFunction`, `Command.*`), and a test that the catalogue has each. `typeOf` (Lowerer.cpp) and
  `declaredTypeOf` (LowererWrapped.cpp) report an internal error in the way of `finishTree()` for a node without a
  type instead of giving `unit`. Missing `<iterator>` includes: `LowererCall.cpp`, `TreeUses.cpp`, `TokenCursor.cpp`.
- [ ] **Step 5: Run test `test-endo-frontend`.** Expected: PASS, with no other expected text changed than in tests of
  copies of generic local functions (D14); name those in the commit message.
- [ ] **Step 6: Commit** `refactor(frontend): one analysis of who finishes a value, in front of the lowering`.

### Task 3: Close the gaps in ownership

**Files:** Modify `src/frontend/check/Ownership*.{hpp,cpp}`, `ClosedResults.{hpp,cpp}`, `Ownership_test.cpp`,
`docs/strict/language/memory-model.md`; create `tests-strict/errors/owner_*.endo` (three of the rows below, with their
`uses` lines).

**Interfaces:** Consumes Task 2; no signature changes.

**The model.** Each path through the body of an arm, block or function has a state for each new value: *open*,
*closed*, *given on* or *unclear* (after branches or a loop with different states). `File.close x` makes it closed. A
value is *new* if it comes from a call whose declared result type can hold an owned value outside of type variables;
what stands for a type variable comes from the arguments, so it is as new or kept as they are, and *new* if one of
them is a function that makes such a value. Another name for the same value (`match h with | y -> …`) shares its
state.

- [ ] **Step 1: Write failing tests.** `make: str -> result<FileHandle, str>`, `same x = x`,
  `look: FileHandle -> i64`, as in `OwnershipWarnings_test.cpp`; `Body` is the body of `| Ok h -> …` on `make p`
  unless it says more:

  | Point | Body | Expected |
  |---|---|---|
  | 53 | `if c then File.close h` and then `Some h` | error `'h' may be closed here already`, hint `close it in each path that does not give it out` |
  | 53 | `for _ in [1; 2] do File.close h`, then `Some h` | the same error |
  | 53 | `File.close h`, then `None` | right |
  | 53 | `match (make p, make q) with \| (Ok x, Error _) as r -> Some r.1` | the arm closes `x`: `r.1` is another part |
  | 53 | `match last hs with \| Some h -> look h`, `hs: list<FileHandle>` | right, no warning, nothing is closed |
  | review | `match Option.map (fun p -> File.open p "r") path with \| Some (Ok h) -> look h \| _ -> 0` | the warning `nothing closes 'h' if it is a new value` |
  | 48 | `match h with \| y -> Some y` | right, and `h` counts as given on |
  | 48 | `Some (h, h)`; `(h, h)`; `[h; h]` | error `'h' is given out twice`, hint `a value has one owner: give it out once` |
  | 48 | `Some (same h)` | right, given on |
  | 48 | `Some (wrap h)`, with `wrap: FileHandle -> FileHandle` | warning `'h' is closed at the end of this arm, and 'wrap' may give it out` |
  | 48 | `let use f = (File.open p "r")?`, then `match f with \| y -> Ok y` | error `'f' is closed at the end of this block` |
  | 23 | in a `seq`: `match hs.head with \| Some h -> yield look h \| None -> ()` | right: this arm closes nothing |
  | 23 | in a `seq`: `match make p with \| Ok h -> yield look h \| Error _ -> ()` | today's error |
  | 28, 30, 32 | the first four rows of today's test "an arm names a value that may be new" | today's warnings, now also from `examine()` |
- [ ] **Step 2: Run the test case.** Expected: FAIL.
- [ ] **Step 3: Implement.** Points 20 and 28 to 32 are done with R112 and the warnings; do not add cases for them.
- [ ] **Step 4: Run test `test-endo-frontend`, then `ctest --preset clang-debug -R '^endo-test-strict'`.** Expected:
  PASS.
- [ ] **Step 5: Bring the page up to date:** "`endo check` does not follow a file everywhere" names what is left: a
  file that a function keeps or closes that takes it as an argument.
- [ ] **Step 6: Commit** `fix(frontend): follow an owned value through branches, loops and other names`.

### Task 4a: Infer effects: values and calls

**Files:**
- Create:
  `src/frontend/check/{EffectGraph.hpp,EffectGraph.cpp,EffectGraph_test.cpp,EffectInference.hpp,EffectInference.cpp,EffectWalk.hpp,EffectWalk.cpp,EffectWalkCall.cpp,EffectWalkCommand.cpp,EffectWalkState.cpp,EffectInference_test.cpp}`
- Modify: `src/frontend/check/Modules.hpp` (fields only)

**Interfaces:**
- Consumes: Task 1, with `Endings`; `TypedFile` (every expression has its final type, every generic use its
  `typeArguments`).
- Produces:

  ```cpp
  // EffectInference.hpp
  enum class CauseKind : uint8_t { Call, Command, Prints, Redirect, Pattern, Home, Property, Export, Finishes, Ref, Variable, Loop, Sequence, Recursion };
  /// Why a body has an effect.
  struct EffectCause
  {
      typedtree::Effect effect {};
      CauseKind kind {};
      std::string name;                      ///< What is called or used, as the source writes it; can be empty.
      SourceRange range;                     ///< Where.
      std::optional<syntax::NodeId> through; ///< The definition in this file that brings it, to follow the way.
  };
  struct BodyEffects
  {
      LatentEffects effects;                 ///< All of them, where callers count what is declared (D4).
      /// The same, but with what the definitions of this file really do. Of an exported one, what it declares counts
      /// too. This is what a fix writes, so that few passes are enough. The `diverge` of an EndingOf with a `measure`
      /// is not in it.
      typedtree::EffectSet complete;
      std::vector<EffectCause> causes;       ///< The first in the source for each effect, in the order of the places.
  };
  /// A function that is given where its effects are not allowed.
  struct EffectMismatch
  {
      enum class Kind : uint8_t { Argument, Written, Field, Lazy, Seq };
      Kind kind {};
      SourceRange range;
      typedtree::EffectSet given;            ///< Empty if `what` is the reason.
      typedtree::EffectSet allowed;
      std::string taker;                     ///< The function that takes it, or the field.
      std::string what;                      ///< The parameter whose effects are not known, or the local ref; else empty.
      std::string helper;                    ///< A local function whose uses share their effects, if that is the reason.
      std::optional<SourceRange> written;    ///< The FunctionType in this file that would have to change.
  };
  struct EffectsOfFile
  {
      std::unordered_map<syntax::NodeId, BodyEffects> bodies;       ///< By the NamePattern, `get` or `set`, also of local functions.
      std::unordered_map<syntax::NodeId, EffectScheme> definitions; ///< The types of the names at the top level only, by NamePattern.
      BodyEffects main;                                             ///< The code at the top level.
      std::vector<EffectMismatch> mismatches;                       ///< In the order of the places.
  };
  [[nodiscard]] EffectsOfFile inferEffects(TypedFile const& file, Endings const& endings, Catalogue const& catalogue,
                                           ModuleExports const& imported);
  ```

  `ModuleValue` gets `std::optional<ValueEffects> effects` with
  `struct ValueEffects { EffectScheme type; LatentEffects get; LatentEffects set; }`; `TypePart` and `ConversionParts`
  get `EffectScheme effects` for their (base) types. Nothing fills them before Task 6; a missing one counts as no
  effects. `EffectWalk` (EffectWalk.hpp) has the walk; Tasks 4b and 4c each own one source file of it,
  `EffectWalkCommand.cpp` and `EffectWalkState.cpp`. Here these have stand-ins that never lose anything: a command and
  `let use` have the effect `process`, reading or writing a property has `process, state`, a use of a `ref` or of a
  top-level `let mut` has `state`.

**The algorithm.**
1. A *shape* is a type of the file with one node of the graph for each `->`. A node has a set of effects, of
   parameters of the definition at the top level around it, and of local refs. `a ⊆ b` is an edge with a cause. Solve
   with a worklist; the first cause that brings an effect to a node stays, which gives the shortest way back.
2. A value of shape `s` used where `t` is expected gives `s ≤ t`: at each `->` an edge from `s` to `t`; results and
   the contents of `list`, `option`, `result`, tuples, `lazy` and `seq` in the same direction, parameters of functions
   in the opposite one, `ref` and the arguments of named types in both. Patterns take shapes apart by the same rule,
   and an assignment to a `let mut` flows into its shape. Fields and cases take their shape from the declaration, with
   the shapes of the type arguments put in.
3. A definition at the top level gets nodes for its parameters. In a **written** function type, an outermost arrow
   without `uses` has the number of the parameter; all others have the written set as an upper limit. In a parameter
   **without a written type**, each arrow that the argument provides has the number, also inside a list or record; an
   arrow inside of what the function gives *to* it has what the body puts there. **The numbers count the parameters of
   the *type* of a name at the top level:** its arrows in a row up to the first result that is no function, whether
   the head, a `fun` in the body or a partial application provides them. So `let mk () = fun f -> f ()` has parameter
   1, and `let runAll = each (fun g -> g ())` has parameter 0. Every other arrow that a caller provides, such as the
   parameter of a function inside a list that is returned, has the limit "none", like a written one without `uses`.
   When its recursive group is solved, `EffectScheme` is read off. A definition that declares its effects has those of
   its head; what the head leaves open follows the second paragraph on written types in Task 1: `uses` sets only the
   set at arrow `n`, a parameter without a written type has its number there and at the arrows it provides, a result
   without one is inferred.
4. **A use, called or only mentioned, gets a new shape of the whole type.** Each number at an arrow becomes edges from
   those arrows of that parameter, in this shape, that carry the number. Arguments then flow into the parameters by
   rule 2. Inside its own recursive group, and for every local definition, all uses share the nodes; only the shapes
   of the type arguments are new for each use. A mismatch that arises because a local definition is used in two places
   with different limits names that definition in `helper`.
5. Calling a known function with `n` arguments adds arrow `n`; with fewer, nothing is added, and the arrow stays in
   the type of the result; with more, the rest is a call of a value. For a function with `...rest`, `n` counts the
   parameters in front of it: a call by name with at least that many arguments (`argumentsOf`, `fixedArguments` in
   CallArguments.hpp) adds the arrow of its last parameter. Calling a value adds **all** arrows of its type up to the
   first result that is no function; a named type that stands for a function type counts as that.
6. The body of a `lazy` or `seq` has a node of its own whose limit is "none", and for `seq` `diverge`. A parameter's
   number in it is a mismatch too, with the parameter in `what` (D3).
7. `ref`, `force`, `args` and the cases have no `val`: one table beside `LanguageValues` (BuiltinSchemes.cpp) names
   their effects; `ref` has `state`, unless Task 4c finds it local.
8. A type with more than 1,000 arrows gets one node for all of them. That is coarser, and never misses an effect.

- [ ] **Step 1: Write failing tests.** `EffectGraph_test.cpp`: chains, circles, shortest cause, 100,000 nodes in a row
  without recursion. `EffectInference_test.cpp`, written as `toString(scheme, effects)`, or the set of a body; `m:` is
  the top-level code:

  | Program | Expected |
  |---|---|
  | `let f () = println 1` | `f`: `console` |
  | `let apply f x = f x`, `apply println 1` | `apply`: arrow 2 has parameter 0; `m: console` |
  | `let callIt g = g ()`, `apply callIt (fun () -> println 1)` | `m: console` |
  | `let outer f = …` with `let inner x = f x` and `inner 1`; `outer println` | `outer`: parameter 0; `m: console` |
  | `let runAll steps = for step in steps do step ()`; `runAll [(fun () -> println "build")]` | `m: console`; with only pure steps `none` |
  | `let give k = k println`; `give (fun g -> g 1)` | `m: console` |
  | `let shout = map (fun (s: str) -> println s)` | `m: none`; `shout`: `list<str> -> list<unit> uses console` |
  | the same, then `ignore (shout ["a"])` | `m: console` |
  | `let p: str -> unit uses console = (println _)` at the top of a module | `m: none` |
  | `for g in [(fun (x: i64) -> println x); (fun _ -> ())] do g 1` | `m: console` |
  | `match [(fun () -> println 1)] with \| g :: _ -> g () \| [] -> ()`; the same through `Some`, a record pattern, a case of a union and `as` | `m: console` each |
  | `let (f, n) = ((fun (x: i64) -> println x), 1)`, `f n`; `(fun (g, x) -> g x) (println, 1)` | `m: console` each |
  | in a function: `let mut act = fun () -> ()`, `act <- (fun () -> println 1)`, `act ()` | `console` |
  | `let id x = x`, `(id (fun () -> println 1)) ()` | `m: console` |
  | `[["a"]] \|> map (map println)`; `["a"] \|> each (fun s -> println s)` | `m: console` each |
  | `(trim >> println) "a"`; `(println _) "a"` | `m: console` each |
  | `let later (u: str) = fun () -> fetch u`, `ignore (later "a")` | `m: none`; with `(later "a") ()`: `fs.write, net, random` |
  | `let compose f g = fun x -> g (f x)` | arrow 3 has parameters 0 and 1, no mismatch; `(compose trim println) "a"`: `console` |
  | `type H = { run: i64 -> unit uses console }`, `let go (h: H) = h.run 1` | `go`: `console` |
  | `type Handler = str -> unit uses net`, `let go (h: Handler) = h "a"` | `go`: `net` |
  | `let run (f: unit -> unit uses net) = f ()` | `run`: `net`; `run (fun () -> println 1)` is a mismatch `Argument`, given `console`, allowed `net` |
  | `let rec go f xs = match xs with \| [] -> () \| x :: rest -> (f x; go f rest)`, on several lines | parameter 0 only |
  | the same, but the inner call is `go (fun y -> println y) rest` | `console` and parameter 0 |
  | `let log (prefix: str) ...parts = println (join " " (prefix :: parts))`, `log "a"`; `log "a" "b"` | `m: console` each |
  | `time (fun () -> println 1)` | `m: console, clock` |
  | script: `let run f`, `uses console`, `= …` with `println "x"` and `f ()`; `run (fun () -> ignore (fetch "a"))` | `m: console, fs.write, net, random` |
  | script: `let mk (u: str)`, `uses none`, `= fun () -> fetch u`; `(mk "a") ()` | `m: fs.write, net, random`; `mk "a"` alone `none` |
  | `let mk () = fun f -> f ()`; `(mk ()) (fun () -> println 1)` | `mk`: arrow 2 has parameter 1; `m: console` |
  | `let runAll = each (fun g -> g ())`; `runAll [(fun () -> println 1)]` | `m: console` |
  | `let mk2 () = fun f -> lazy (f ())` | mismatch `Lazy`, `what` = `f` |
  | `let hs () = [fun f -> f ()]`; `match hs () with \| h :: _ -> h (fun () -> println 1) \| [] -> ()` | mismatch `Argument`, allowed `none` |
  | a local `helper g = g ()`, used once with a function that prints and once in the body of a `lazy` | mismatch `Lazy`, `helper` = `helper` |
  | `exec "ls"` with one argument | `m: none` |
  | a function with `uses net` in its head whose body does nothing | callers get `net` |
  | an exported function without `uses` that calls `println` | its callers get nothing in `effects` and `console` in `complete` |
  | `for x in s do ()` with a `seq`; `Seq.take 3 s` | `diverge` |
  | `seq { while true do yield 1 }` | right, `m: none` |
  | `lazy (println 1)`; `seq { yield (env "A") }` | mismatches `Lazy`, `Seq` |
  | `let later f = lazy (f ())`; `let mapSeq f (s: seq<'a>) = seq { for x in s do yield (f x) }` | mismatches `Lazy`, `Seq` with `what` = `f`; right with `(f: unit -> 'a uses none)` |

  Time: 2,000 functions in a row, one group of 200, and a list of 10,000 lambdas take at most 6 times as long as half
  of each (`ProcessorTime_testing.hpp`).
- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: does not build.
- [ ] **Step 3: Implement.** Use `calleeOf` and `givenIn` (ValueParts.hpp) for calls behind a dot or in a pipe. What
  stands in conditions (`requires`, `assert` …) has no type yet and is left out. A kind of node that the walk does not
  know must fail to compile: no `else` branch that says "no effect". `complete` comes from a second solution of the
  same graph.
- [ ] **Step 4: Run test `test-endo-frontend`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): infer the effects of functions and values`.

### Task 4b: Infer effects: commands, properties, and what ends a block

**Files:** Modify `src/frontend/check/EffectWalkCommand.cpp`; create `src/frontend/check/EffectWalkCommand_test.cpp`.

**Interfaces:** Consumes `EffectWalk` of Task 4a, `BuiltinCommand::effects`, `TypedFile::commands`,
`builtinCommandOf`. No new ones.

- [ ] **Step 1: Write failing tests:**

  | Program | Effects |
  |---|---|
  | `& git log`; `(& git log)?` | `process` |
  | `& cat a.txt \| grep b` on a line of its own; in `(…)` | `console, fs.read`; `fs.read` |
  | `& cat a.txt > out.txt`; `& sort < in.txt`; `& echo *.txt`; `& ls ~` | adds `fs.write`; `fs.read`; `fs.read`; `env` |
  | `& git log \| (each println)`, a stage with a function | `process` and the effects of the function |
  | `(& tr a b)`; `(& cat)`; `(& grep x)`: a first stage that reads the terminal | `console` and its own |
  | `(& cat (path))`; `(& cat ...paths)` | `fs.read`, since a computed argument is data (R158, Task 10b); `console, fs.read` |
  | `(& echo a \| tr a b)`; `(& tr a b < in.txt)` | `none`; `fs.read` |
  | `let ll ...args = & ls -l ...args`, then `ll ()`, `ll "-a"` | `m: console, fs.read` each |
  | `let export X = "a"`; `println (env "X")` | `env`; `console, env` |
  | init.endo: `Prompt.layout <- …`; a prompt function that calls `File.exists` | `state`; `fs.read, state` |
  | a property of the file with `get` and `set`, read and written | the effects of the one that is used |
  | `Completion.register "a" (fun _ _ -> …)` with `& git branch`, as in `data/strict/completers/cmake.endo` | `m: process, state` |
  | `let finish (h: FileHandle): unit = (let use same = h; ())` | `fs.write`, cause `Finishes`. That it closes what the caller owns is known and no error here: it can be forbidden only when parameters say who owns them, which comes with the design for ownership |
- [ ] **Step 2: Run the test case.** Expected: FAIL, `process` for all commands.
- [ ] **Step 3: Implement.** Which built-in commands read the terminal as a first stage without `<` is one table: `tr`
  and `tee` always; `cat` `cut` `head` `sort` `tail` `uniq` `wc` unless the last word is no option and the word before
  it is none either; `grep` the same, with two such words. In doubt it is `console`. `let use` adds the effects of the
  function that finishes its type.
- [ ] **Step 4: Run test `test-endo-frontend`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): infer the effects of commands and properties`.

### Task 4c: Infer effects: refs and variables

**Files:** Modify `src/frontend/check/EffectWalkState.cpp`; create `src/frontend/check/EffectWalkState_test.cpp`.

**Interfaces:** Consumes `EffectWalk` of Task 4a. No new ones.

**The rule.** A `ref` that meets the first half of D9 is an entry of its own in the sets, beside effects and
parameters. It stays one only on the body of the function that makes it and on the arrows of lambdas and local names
inside. It counts as `state`, for the whole function, as soon as it reaches anything else: a field or case, a written
type, an arrow in the type of a parameter of the function around it, the type of the result. The body of a `lazy` or
`seq` counts as the function that makes a ref bound in it; a ref that is made outside and used inside is a mismatch
`Lazy` or `Seq`, with the ref in `what`. The nodes that a use of another function gets, as in
`each (fun x -> n <- …)`, count as inside. When the function is done, an entry that stayed inside disappears. The
top-level code of a script is such a function; for its functions and properties, a top-level `ref` or `let mut` is
`state`. In session files and at the prompt every top-level one is.

- [ ] **Step 1: Write failing tests:**

  | Program | Effects |
  |---|---|
  | `let count (xs: list<i64>) = …`: `let n = ref 0`, `xs \|> each (fun x -> n <- n.value + x)`, `n.value` | `none` |
  | the same with `let add x = n <- n.value + x` and `xs \|> each add` | `none` |
  | `let counter () = …`: `let n = ref 0`, and `fun () -> n <- n.value + 1` as the result | `state` at both arrows |
  | `type Counter = { next: unit -> i64 uses state }`, `make ()` gives `{ next = fun () -> … }` over a local `n` | `state`; without `uses state` in the field a mismatch `Field` |
  | `let total (xs: list<i64>) = lazy { … }`: in it `let acc = ref 0`, `xs \|> each (fun x -> acc <- acc.value + x)`, `acc.value` | `none`, no mismatch |
  | `let ticks (): seq<i64> = …`: `let n = ref 0`, a `seq` that changes and yields it | mismatch `Seq`, `what` = `n` |
  | `let knot (): i64 = …`: `let r = ref (lazy 0)`, `r <- lazy (force r.value + 1)`, `force r.value` | mismatch `Lazy`, `what` = `r` |
  | `let run k = …`: `let n = ref 0`, `k (fun () -> …)` over `n`; `let next = run (fun g -> g)` | `run`: `state` |
  | `let bump (c: ref<i64>) = c <- c.value + 1`; `let same = r` for a local `r`; `[ref 1]` | `state` each |
  | `let fresh () = [1; 2] \|> map ref` | `state` |
  | script: `let total = ref 0`, `total <- 1`; and if a function of the script writes it | `m: none`; `state` in both |
  | script: a top-level `let mut` used by top-level code; by a function | `none`; `state` in both |
  | module: `let table = ref []`, used by an exported function | `m: none`; `state` |
- [ ] **Step 2: Run the test case.** Expected: FAIL, `state` where `none` is expected.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run test `test-endo-frontend`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): tell local refs from shared state`.

### Task 5a: What ends: one function, and loops

**Files:** Create `src/frontend/check/{Endings.cpp,EndingsSizes.hpp,EndingsSizes.cpp,Endings_test.cpp}`. Modify
`src/frontend/catalogue/Catalogue.cpp` (allow `decreases` in library files), `src/frontend/check/ClauseFinder.cpp`
(D12: the lowering no longer writes `decreases` into the tree's `notChecked`), `src/runtime/library/Prelude.endo`
(`mergeAll` gets `decreases length runs`), `docs/internals/typed-tree.md` (section "Unchecked clauses"),
`tests-strict/recursion/skipped.txt`.

**Interfaces:**
- Consumes: `Endings.hpp` from Task 1, `TypedFile`.
- Produces:
  `[[nodiscard]] Endings findEndings(TypedFile const& file, Catalogue const& catalogue, ModuleExports const& imported, Reports& reports);`
  It reports only the error about a `decreases` that names nothing which changes.

**Sizes.** Each value has a relation to a parameter `p` of the function around it:

| Relation | When |
|---|---|
| *same* | `p` itself, or another name for it (`let`, `as`, a name as pattern) |
| *part* | bound by a pattern inside of a case, list, tuple or record of `p` or of a part; a field of a record that is one; an element of a list that is one, or whose elements are |
| *elements are parts* | a list whose elements are parts, but which is none itself, such as `filter p rest` |
| *smaller* | `p` is a whole number and the value is `p - k` or `p + k` (`k` a literal from 1 up; not both signs for one `p` in a group); and `p` occurs in the subject or guard of a `match` or in the condition of an `if` of the function |
| *unknown* | everything else. Always: what is read from a `ref` (`.value`), comes out of `force` or a call, and every `let mut` |

**What a function gives to the function it takes** follows from its type, so there is no table of `map`, `fold` and
the others: if a parameter has the type `… 'a …`, its values of type `'a` come from the other arguments that can give
an `'a`: a value, `list`, `option` or tuple of it. An `'a` in any other type, also in the result of a function, is
unknown. If all of them give parts, the lambda's parameter is a part. In the same way, the elements of a result
`list<'a>` are parts. So `items |> map depth`, `fold 0 (fun acc c -> acc + size c) children` and
`children |> filter visible |> map size` work, and in `reduce combine xs` the arguments of `combine` are unknown,
since `combine` itself gives such values. **A partial application that is given to a function is the lambda that takes
the rest:** `each (show (indent + 2))` is `each (fun c -> show (indent + 2) c)`.

**Deciding.** Choose a parameter that is *same*, *part* or *smaller* in all calls that are left, and *part* or
*smaller* in at least one; drop those calls; repeat until none is left (this finds lexicographic orders). Parameters
that only need *same* and *part* are chosen first, so `drop (count - 1) rest` is shown to end by its list. If every
step was a *part*: `Shown`. If a *smaller* was needed, or there is a `decreases`: `WaitsForProof`. Otherwise
`NotShown`. Any other use of the function as a value is a call with unknown arguments. Calls inside the body of a
`seq` do not count.

A `while` is `WaitsForProof` if it has a `decreases`, or if one side of a comparison in its condition (also in one
part of an `&&`) is a whole-number `let mut` or a local `ref`'s `.value` that the body only changes by `v ± k`, all in
one direction, at least once outside of a branch and in front of any `continue`. Otherwise `NotShown`. A `for` needs
nothing here; one over a `seq` has `diverge` from Task 4a.

A written `decreases` has to name something that can change: a parameter that is not *same* in at least one call of
the circle, a `let mut` that the body of the loop assigns, or any `ref`. Otherwise it is an error:
`nothing in this 'decreases' changes from one call to the next` (`… from one round to the next`), hint
`name what gets smaller, or write: uses diverge`.

- [ ] **Step 1: Write failing tests**, one row each:

  | Program | Ending |
  |---|---|
  | `sum` over `h :: t`, `revAcc (h :: acc) t`, a tree with `Node (l, v, r)` | Shown |
  | `type Tree = { name: str; items: list<Tree> }`, `depth t` through `t.items \|> map depth`; through `for`; `[for c in t.items -> depth c]`; `fold`; `filter` and `map` | Shown |
  | `let rec show (indent: i64) (t: Tree): unit = …` with `t.items \|> each (show (indent + 2))` | Shown |
  | `[t] \|> each depth`; `(t :: t.items) \|> each depth`; `Some t \|> Option.map depth` | NotShown |
  | Prelude's `mergeOnto` (one of two lists gets shorter) | Shown |
  | `factorial (n - 1) …`, `fib (n - 1) + fib (n - 2)`, Ackermann, `count (i + 1)` with `if i < n` | WaitsForProof |
  | `gcd b (a % b)`, `half (n / 2)`, binary search, quicksort over `filter (_ < x) rest`: without a clause | NotShown |
  | the same with `decreases b`, `decreases n`, `decreases hi - lo`, `decreases length xs` | WaitsForProof |
  | `f (n - 1)` in one call and `f (n + 1)` in another; `f xs` unchanged; Collatz | NotShown |
  | `f (n - 1)` where nothing looks at `n` | NotShown |
  | `type Node = { next: ref<option<Node>> }`, a walk through `n.next.value`, which can be a circle | NotShown |
  | `f (tail xs)`; `reduce` with the function itself; `let g = f` in the body of `f` | NotShown |
  | a function whose only call of itself stands in a `seq` | no entry |
  | `while i < 5 do i <- i + 1`; `while x > 0 && ok do x <- x - 2`; the same with a local `ref` | WaitsForProof |
  | `while true do …`, `while n != 1 do` (Collatz), `x <- x / 2`, a counter changed only in an `if` | NotShown |
  | `decreases 0`; `decreases xs` with `f xs`; in a loop `decreases n` where only `i` changes | the error above |

  | `while not (isEmpty queue.value) do` with `decreases length queue.value` and `pop queue` in the body; a recursive `drain q` with `decreases length q.value` and `drain q` | WaitsForProof, no error |
  | two functions with `decreases n`, where one call passes `n` on and the other `n - 1` | no error |

  `gcd b (a % b)` has the `measure` `b`, `half (n / 2)` and a loop with `x <- x / 2` have `n` and `x`; all others have
  none. All functions of `Prelude.endo` are `Shown` except `replicateOnto` and `mergeAll`, which are `WaitsForProof`.
  2,000 calls in one function stay within the time test of Task 4a. In `LoweringClauses_test.cpp`, a function with
  only `decreases n` has an empty `notChecked`; with `requires` too, only that.
- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: does not link.
- [ ] **Step 3: Implement.** A list of relations for each name in scope; no graph over the whole program.
  `ClauseFinder.cpp` and `Prelude.endo` go into **one** commit: the build compiles the library ahead of time and stops
  at a function whose `notChecked` is not empty.
- [ ] **Step 4: Run tests `test-endo-frontend` and `test-endo-program`** (the second one needs `endo-program`, so the
  library is compiled; it has a program with `sort`), and write the `skipped.txt` lists anew with
  `endo-test --dir tests-strict --write-skipped`. Expected: PASS; the difference only removes lines or the word
  `decreases`.
- [ ] **Step 5: Commit** `feat(frontend): find out which recursion and loops end`. Tell the engine's session first:
  its document changes, its code does not.

### Task 5b: What ends: functions that call each other

**Files:** Modify `src/frontend/check/{Endings.cpp,EndingsSizes.cpp}`; create
`src/frontend/check/{EndingsGroup.cpp,EndingsGroup_test.cpp}`.

**Interfaces:** Consumes Task 5a, where a group of several that call each other in a circle is `NotShown`. No new
ones.

**Deciding.** One parameter for each function of the circle, such that every call gives *same*, *part* or *smaller*
from the caller's to that of the callee, and no circle consists of *same* only. Try at most 64 combinations, the
parameters in their order, those with parts first. Only parts: `Shown`. A *smaller*, or a `decreases` at each function
of the circle: `WaitsForProof`. Otherwise `NotShown`, for all of them.

- [ ] **Step 1: Write failing tests:**

  | Program | Ending |
  |---|---|
  | `let rec size t = … sizeAll t.items … and sizeAll ts = match ts with \| [] -> 0 \| t :: rest -> size t + sizeAll rest` | Shown, both |
  | the same with a third function that passes its list on unchanged | Shown |
  | `isEven`/`isOdd` with `n - 1` | WaitsForProof |
  | `f n = g n`, `g n = f n`; a circle where one call goes up and one down | NotShown |
  | three functions, only one of them with `decreases` | NotShown |
  | two functions with `and` of which only one calls the other | no entry |

  200 functions in one group stay within the time test.
- [ ] **Step 2: Run the test case.** Expected: FAIL.
- [ ] **Step 3: Implement.** Tarjan's algorithm with an explicit stack finds the circles.
- [ ] **Step 4: Run test `test-endo-frontend`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): find out which groups of functions end`.

### Task 6: The rules, their messages and their corrections

**Files:**
- Create: `src/frontend/check/{EffectRules.hpp,EffectRules.cpp,EffectMessages.cpp,EffectRules_test.cpp}`,
  `src/frontend/{Fixes.hpp,Fixes.cpp,Fixes_test.cpp}`
- Modify: `src/frontend/{Diagnostic.hpp,Diagnostic.cpp}`,
  `src/frontend/check/{Reports.hpp,Checker.hpp,Checker.cpp,Inference.hpp,Inference.cpp,Library.hpp,Library.cpp,RuleExports.cpp,TestProgram.hpp}`,
  `src/frontend/catalogue/WriteLimits.cpp`, `src/program/{Program.hpp,Program.cpp}`, `src/endo-test/IsolineRunner.*`

**Interfaces:**
- Consumes: Tasks 1, 4a to 4c, 5a, 5b.
- Produces:

  ```cpp
  // Diagnostic.hpp
  struct TextEdit { SourceRange range; std::string text; };  ///< An empty range inserts.
  // Diagnostic gets: std::vector<TextEdit> fix;             ///< What corrects it for certain; empty if nothing does.

  // Fixes.hpp
  /// @return The text with the fixes of all diagnostics. Of two that overlap, the first one counts.
  [[nodiscard]] std::string applyFixes(std::string_view source, std::span<Diagnostic const> diagnostics);

  // EffectRules.hpp
  enum class EffectChecks : uint8_t { Off, On };
  /// Task 11 of plan 1.2 turns this on, and a later change removes it.
  inline constexpr auto DefaultEffectChecks = EffectChecks::Off;
  enum class EffectPlace : uint8_t
  {
      File,          ///< Its top-level code declares its effects.
      LoadedSession, ///< `init.endo` or a sourced file that the prompt runs: a wrong `uses` line is a warning.
      TypedLine,     ///< It has nothing to declare.
      Library,       ///< A library file. As a module.
  };
  void checkEffects(RuleInput const& input, EffectsOfFile const& effects, Endings const& endings, EffectPlace place, Reports& reports);
  ```

  `Checker(Catalogue const&, ModuleSource&, EffectChecks effects = DefaultEffectChecks)`. `TypedFile` gets
  `std::optional<EffectsOfFile> effects` and `Endings endings`; `interfaceOf` fills the fields of Task 4a from them.
  `program::compile` and the runner of endo-test take the value too, as a last parameter with the default, so that a
  test can choose. `CheckResult` gets `std::optional<typedtree::EffectSet> effects`: those of its top-level code with
  all that it calls, as inferred; only text for people is shortened with `shortest()`. Nothing with `Off`. `Reports`
  can add a diagnostic with notes and a fix, and keeps the notes behind it when it sorts.

**What is compared.** For a definition with `uses`: what its body has must be in `withImplied(declared)`, and each
number in the body must stand at arrow `n`; otherwise: `'f' calls 'g', whose effects its type does not state`, at the
call. An exported function of a module without `uses` declares nothing, so it must be pure. Private functions, local
ones, inline modules in a script, and everything in scripts and session files is free to have no `uses`. The top-level
code of a script or session file is compared with the file's line, as if a missing line said `none`. That of a module
must have no effect at all (D10), which replaces the entry `module top level` of `findNotChecked`. An exported value
that holds functions with effects needs a written type that states them (D4). Parameters whose effects are added need
no words anywhere, except in a written type (D3).

- [ ] **Step 1: Write failing tests.** `EffectRules_test.cpp`, with the message, the hint and the text after
  `applyFixes`. The names in `<…>` stand for the parts that change.

  | Situation | Message | Hint |
  |---|---|---|
  | module: `let load (u: str): result<str, str> = fetch u` in line 7 | `'load' uses fs.write, net and random, since it calls 'fetch' in line 7` | `write: uses fs.write, net, random` |
  | the same with `uses net` | `'load' uses fs.write and random, since it calls 'fetch' in line 7` | `write: uses net, fs.write, random` |
  | two causes | the first as above; a note for each further one: `it also uses console, since it calls 'println' in line 9` | one hint with all |
  | through a private `get` | `'load' uses fs.write, net and random, since it calls 'get' in line 9`, then the note `'get' uses them, since it calls 'fetch' in line 3`; at most four notes | |
  | script without the line | `the top-level code uses console, since it calls 'println' in line 2` | `write before the first statement: uses console` |
  | module: `println "a"` or `let home = env "HOME"` at the top level | `the top-level code of a module must be pure, but it uses env, since it calls 'env' in line 1` | `move it into a function` |
  | recursion that is not shown to end | `'f' may never finish, since it calls itself in line 3 and nothing shows that this ends` | `write 'decreases …' with what gets smaller, or: uses diverge` |
  | the same, but `EndingOf::measure` is known: `gcd b (a % b)`, `half (n / 2)`, `x <- x / 2` | the message of the row above or below | `write: decreases b`, or: `uses diverge` |
  | for all rows on endings | reported at the function itself, also if it is private or local; its callers get no error about `diverge` | never a fix (D11) |
  | a loop, the same | `'f' may never finish, since nothing shows that the loop in line 4 ends` | `write 'decreases …' at the start of its body, or: uses diverge` |
  | `run println`, where `run` takes `unit -> unit uses net` | `this function uses console, but 'run' takes one that uses only net` | `add console to the type of the parameter` (own file), otherwise none |
  | `let later (u: str): (unit -> unit) = fun () -> println u` | `this function uses console, but its written type says that it is pure` | `write: unit -> unit uses console` |
  | a field `run: i64 -> unit` gets `println` | `this function uses console, but the field 'run' takes a pure one` | `write in the type: run: i64 -> unit uses console` |
  | exported `let compose (f: 'a -> 'b) (g: 'b -> 'c): 'a -> 'c = fun x -> g (f x)` | `'compose' gives out a function that calls 'f', so the type of 'f' has to state its effects` | `write (f: 'a -> 'b uses none), or take the last argument too: let compose f g x = …` |
  | exported `let handlers = [fun (s: str) -> println s]` | `'handlers' holds functions that use console, but its type does not say so` | `write let handlers: list<str -> unit uses console>` |
  | `run steps`, where a parameter without a written type cannot take the function | the message of `run println` | `write the type of the parameter: (steps: list<unit -> unit uses console>)` |
  | `let later f = lazy (f ())`; the same with `seq` | `a 'lazy' has to be pure, but this calls 'f', whose effects are not known` | `write (f: unit -> 'a uses none)` |
  | a `lazy` or `seq` that uses a local ref | `a 'lazy' has to be pure, but this uses the ref 'n'` | `read its value before the 'lazy'` |
  | one of the messages above or below, with a `helper` | | `move 'helper' to the top level`, instead of the hint of its row |
  | `lazy (println 1)` | `a 'lazy' has to be pure, but this uses console` | `make it a function: fun () -> …` |
  | `lazy (loop ())` with `diverge` | `a 'lazy' has to end, but this may never finish` | the same |
  | `seq { yield (env "A") }` | `a 'seq' has to be pure, but this uses env` | `read what is needed before the 'seq'` |
  | a script says `uses console, net` and only prints (warning) | `net is declared, but nothing here uses it` | `write: uses console` |
  | `uses net, disk` | `unknown effect 'disk'`; for `fs` the hint `write fs.read or fs.write`; otherwise the closest name (ClosestName.hpp) | |

  Causes other than a call: `runs 'git'`, `prints`, `writes to a file`, `reads the names of files`,
  `reads the home folder`, `uses 'Prompt.layout'`, `sets the variable 'X'`, `closes 'h' at the end of its block`,
  `uses the ref 'total'`, `uses the variable 'n'`, `goes through a seq`, each with `in line N`: one table by
  `CauseKind`.

  Right, without a word: D7's `uses process, net` (but a script with `uses process` that also writes a shared ref gets
  the error for `state`); `uses none`; a script that is pure and has no line; `map`-like exported functions; every
  program in the tables of Tasks 4a to 4c that has no mismatch, once with the line that `applyFixes` writes.

  One mistake: a module where thirty exported functions call one exported function that lacks `uses net` gives **one**
  error. A script that calls `h "a"` for the `h` in `Tools.handlers` has `console` also while `Tools` is wrong. With a
  syntax or type error in the file, no effect error is reported.

  `Fixes_test.cpp`: the line goes in front of the first statement, with an empty line behind it, behind a `#!` line,
  head comments and directives and in front of a comment that touches the statement; CRLF stays CRLF; a byte order
  mark stays first; in an existing line, the names that stay keep their text and order, wrong ones go, and a new one
  goes to the end: `uses process, console` is no mistake; for a function, the line stands between head and `=` with
  the indentation of the head plus four, `=` moves to a line of its own if the body stands on several lines; a
  function type gets ` uses …`, in new parentheses where it is the type of a result. The result parses, and its second
  check gives no fix. `Checker_test.cpp`: with `Off` the results of the whole corpus are equal to those without this
  task; a module whose private function changes its effects is checked anew for its importers.
- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: does not build.
- [ ] **Step 3: Implement.** The text of a fix comes from `BodyEffects::complete`, so one pass corrects a file; it
  keeps the text of the names that stay (D18). `runSteps` calls `findEndings`, `inferEffects` and `checkEffects`
  behind `checkRules`, only with `On` and only without errors so far. The bodies of the library are compared with
  their heads by `endo-write-limits` and by one unit test, with `EffectPlace::Library`, never when `endo` starts;
  `Prelude.endo` and `Seq.endo` get what they lack here.
- [ ] **Step 4: Run test `test-endo-frontend`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): check what files and functions declare with uses`.

### Task 7: `endo check`: one meaning for each word, and `--fix`

**Files:** Modify `src/frontend/check/{NotChecked.hpp,NotChecked.cpp,Checker.hpp,Checker.cpp}`,
`src/shell/{CheckCommand.cpp,CheckCommand_test.cpp,FormatCommand.cpp}`, `src/program/Program.cpp`,
`src/endo-test/IsolineRunner.cpp`, `src/frontend/prompt/PromptCheck.cpp`, `docs/strict/language/check.md`. Create
`src/shell/ReplaceFile.{hpp,cpp}` (`replaceContent` from FormatCommand.cpp).

**Interfaces:**
- Consumes: Task 6.
- Produces: `CheckResult::notChecked` and `struct NotChecked` go. In their place:

  ```cpp
  /// Something that a proof has to show, or that is only read so far.
  enum class WaitingKind : uint8_t { Clause, Ending };
  struct Waiting
  {
      WaitingKind kind {};
      std::string word;   ///< "requires", "where" and so on; "loop" or "recursion".
      std::string name;   ///< For a recursion the function; else empty.
      SourceRange range;
  };
  struct NotSupported { std::string what; SourceRange range; };
  // CheckResult: std::vector<Waiting> waiting; std::vector<NotSupported> notSupported;
  ```

  `notChecked` in the tree keeps its name and its one meaning: clauses whose check at run time is missing. `uses`
  counts nowhere any more.
- `--fix` applies `Diagnostic::fix` of all files that were asked for, never of modules that they only import, and
  writes them as `endo format` does. It always checks with `EffectChecks::On`, takes the files in the order of their
  imports, a module before those that import it, corrects each once, and then reports what is left like a normal run.
  It cannot be combined with `--json` or `--tree`.

- [ ] **Step 1: Write failing tests** in `CheckCommand_test.cpp`. `average.endo` of the pages, with effects on, ends
  with exactly:

  ```
  ok: 1 file, no errors
  not verified: 2 places still need a proof
  waiting for a proof: 1 clause
  ```

  and for a file with a `requires`, a `while` that counts and a recursion with `decreases`:
  `waiting for a proof: 1 clause, 2 loops or recursions`, and below it a line for each loop and function, never only a
  number (D12):

  ```
    count.endo:4:1: whether this loop ends
    count.endo:9:9: whether 'fib' ends
  ```

  With `Off`, the line `not checked yet in any file: effects (uses), whether loops and recursion end` stays; with `On`
  it is gone, as is `notCheckedInAnyFile`. A new line of the report: `may do anything: 3 files use process` and
  `may never finish: 1 file uses diverge`, each only if there is one; `--json` names every place that declares or
  infers one of the two. `--json` has for each file `effects` (a list of names), `waiting` (`what`, place) instead of
  `notChecked`, and for each diagnostic `fix`. `--fix`: a script without a line, a module with a chain of three
  exported functions in one run, a module and a script that imports it, one file that is right and stays untouched
  (its time of change too), a file that cannot be written (exit status 2, named, the others are done), a type error
  (nothing is changed in that file, exit status 1). A second run of `--fix` changes nothing.
- [ ] **Step 2: Run test `test-endo-shell`.** Expected: FAIL.
- [ ] **Step 3: Implement.** The summary keeps its table (`SummaryLines`).
- [ ] **Step 4: Run tests `test-endo-shell`, `test-endo-frontend`, `test-endo-test`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(shell): endo check --fix, and one meaning for what is not checked`. Tell the engine's
  session before it lands: `CheckResult::notChecked` is gone, and its branches may use it.

### Task 8: Effects at the prompt

**Files:** Modify
`src/frontend/prompt/{PromptCheck.hpp,PromptCheck.cpp,Prompt.hpp,Prompt.cpp,PromptScope.cpp,PromptTypes.hpp}` and
their tests;
`src/frontend/check/{ModuleCheck.hpp,ModuleCheck.cpp,Checker.hpp,Checker.cpp,EffectWalkCall.cpp,EffectInference.hpp,BuiltinSchemes.cpp}`;
the comment at `Prompt.lastExitCode` in `Natives.endoi`; `docs/internals/prompt.md`

**Interfaces:**
- Consumes: the line that joins `effects/task-2` (with the prompt front end) and the effects line (`effects/fix-6` and
  what follows it).
- Produces: `PromptPart::effects` (`std::optional<typedtree::EffectSet>`: all effects of this part, as inferred;
  nothing with `Off` or if they are not known, as in `CheckResult`). `PromptFrontEnd` takes an `EffectChecks` as its
  last parameter, with the default. `examineEffects(TypedFile&, Ownership const&, EffectPlace, imports, …)` becomes a
  function beside `checkFile()`, for `Checker` and `checkPart`. `inferEffects` takes the `Ownership` as its second
  parameter.

- [ ] **Step 1: The arms.** `EffectWalk::walkArms` asks `ownership.findArm()` what an arm finishes, instead of
  guessing from the type; the effects of `kind->finishedBy` count. Rows first:
  `[for o in made () do match o with Some h -> …]` with new handles has the effects of closing, `match pass h with …`
  for a handle with a name has not; in a generic local function, an arm finishes nothing (so the case
  "`process, state` for a type variable" goes).
- [ ] **Step 2: Write failing tests** in `PromptCheck_test.cpp`, `PromptFeed_test.cpp` and `SessionFile_test.cpp`,
  with `On`:

  | Input | Expected |
  |---|---|
  | `println 1` | runs; `effects` is `console` |
  | `let load u = fetch u`, then in the next line `load "a"` | no message; `fs.write, net, random` for the second part, none for the first |
  | `git status \| (lines)` | `process` |
  | `rm a.txt`; `cd ..`; `$X` in a word | `console, fs.write`; `console, env`; with `env` |
  | `println $?` | `console, state` (R168) |
  | `let total = ref 0`, then `total <- 1`; `show total` for `let show x = $"{x}"` | `state`; the error `Text` of Task 6, with `total.value` in its hint |
  | `let f (u: str): unit uses net = println u` | the error of Task 6: a written `uses` counts at the prompt too |
  | `run println`, where `run` of an imported module takes a function with `uses net` | the error `Argument` of Task 6 |
  | `let ll ...args = & ls -l ...args`, then `ll -a`, `ll` | `console, fs.read` each, never `process` |
  | `let hi () = println 1`, then `hi` | `console` |
  | `lazy (println 1)` | the error `Lazy`: the same type rules as in files |
  | `while true do ()`; `let rec f x = f x`, then `f 1`; the same beside a program from outside | no message; `diverge`. A typed line declares nothing, so D7 and D11 ask nothing of it |
  | an `init.endo` that prints and has no line | `Ready`, nothing left out, one warning with `write before the first statement: uses console`; also for a sourced file |
  | an `init.endo` with a wrong `uses` at a private function, or a loop that is not shown to end | a warning each, and everything runs |
  | an `init.endo` with a mismatch, such as an impure `lazy` | that statement is left out, like any other mistake |
  | each of the last three as a directory config or a completer | an error; the file does not run (R135; a completer offers nothing) |
  | a definition that is replaced: `let f () = 1`, `let g () = f ()`, `let f () = println 1` | `g ()` stays pure |
  | a name of an earlier line whose effects are not known | `process, state` (D22) |
- [ ] **Step 3: Run the test binary with `[prompt]`.** Expected: FAIL.
- [ ] **Step 4: Implement.** `checkPart` calls `examineEffects` behind `checkRules`, with `EffectPlace::TypedLine`,
  `LoadedSession` for `init.endo` and sourced files, or `File`; the `ModuleInterface` of a part carries the effects to
  the next lines. `checkTyped` calls `findNotChecked` today, which refuses a `uses`: `findClauses` replaces it, and
  `uses` and `decreases` are allowed in a typed line. A typed function whose body has an error keeps no effects, as it
  keeps no type. `Prompt.lastExitCode` is a value, so it has no arrow that could carry `uses`: the names of such
  values stand in a small table beside `makesText()` in `BuiltinSchemes.cpp`, `useBuiltin` adds `state` for them, and
  the comment in `Natives.endoi` says so.
- [ ] **Step 5: Run `[prompt]`, `[effects]` and `test-endo-prompt`.** Expected: PASS.
- [ ] **Step 6: Commit** `feat(prompt): know the effects of each typed line`; step 1 is a commit of its own.

### Task 9: `endo check --signatures`

**Files:** Create `src/frontend/check/{Signatures.hpp,Signatures.cpp,Signatures_test.cpp}`. Modify
`src/shell/{CheckCommand.cpp,CheckCommand_test.cpp}`, `src/frontend/check/Modules.cpp` (the warning of R106),
`tests-strict/module/signature_{matching,mismatch}.endo`, `docs/strict/language/modules-and-imports.md`, and one
section in `check.md`

**Interfaces:**
- Consumes: `TypedFile` with effects, `toString(Scheme, EffectScheme, names)`.
- Produces:

  ```cpp
  inline constexpr auto SignatureHeader = std::string_view { "# Written by 'endo check --signatures'. Do not edit." };
  /// @return The `.endoi` of a module without errors, ending with a line break.
  [[nodiscard]] std::string signaturesOf(TypedFile const& file);
  ```

- [ ] **Step 1: Write failing tests.** For `Tools.endo` with a record, a type with a condition, a generic function
  with a limit, a function with a contract, a property, an inline module, a private function and `///` comments, the
  text is exactly (its own comments in front of each entry):

  ```
  # Written by 'endo check --signatures'. Do not edit.

  type Config = { path: str; port: Port }
  type Port = i64 where self >= 1 && self <= 65535

  /// Reads a config.
  val load : (path: str) -> result<Config, str> uses fs.read
  val largest<'a: ordered> : (xs: list<'a>) -> option<'a>
  val average : (xs: list<i64>) -> option<i64>
  #   requires xs != []
  val twice : (f: 'a -> 'a) -> (x: 'a) -> 'a
  val Inner.limit : i64
  ```

  Order: types, then values, each as in the source. A property is `val name : type` with `# get uses …` and
  `# set uses …` below it if they have effects. Clauses are comments until the grammar of these files has them (1.3);
  they are copied from the source. `parseNatives` reads the text of every module in the corpus without an error;
  without conditions, `Catalogue::load` gives the same types and effects back. A definition has the names of its
  parameters, and its effects count at the last arrow; a type without names is an exported value, and its effects
  count at each arrow: `val handlers : list<str -> unit uses console>`. The comparison leaves out such values. The
  same file always gives the same text. Command: writes `Tools.endoi` beside each module that was asked for; a script
  or session file among the arguments is wrong usage (`'deploy' is a script, and has no signatures`, exit status 2),
  but is passed over in a folder; a module with errors gets none, and an old file stays. A run without the option
  warns `'Tools.endoi' is out of date` with `run: endo check --signatures Tools.endo`, if a file with the header
  differs; a file without the header gets today's warning (R106), one with it none at an import.
- [ ] **Step 2: Run tests `test-endo-frontend` and `test-endo-shell`.** Expected: FAIL.
- [ ] **Step 3: Implement.** It checks with `EffectChecks::On` in any case. `FileModuleSource` looks at the first line
  of the `.endoi` to decide whether to name it in `interfaceFile`.
- [ ] **Step 4: Run both tests.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(shell): endo check --signatures writes what a module offers`.

### Task 10: Effects in the editor

**Files:** Modify `src/lsp/{StrictLspServer.hpp,StrictLspServer.cpp}` and its test,
`src/ide/{Hover.cpp,Hover_test.cpp,TestAnalysis.hpp}`, `src/frontend/{Analysis.hpp,Analysis.cpp}`, `ROADMAP-LSP.md`

**Interfaces:**
- Consumes: `Diagnostic::fix`, `applyFixes`, `declarationOf`, `TypedFile::effects`.
- Produces: `Analyzer` and `StrictLspServer` take an `EffectChecks` as their last parameter, with the default, and
  hand it to the `Checker`. `textDocument/codeAction` in the table of requests, with the capability
  `codeActionProvider: { codeActionKinds: ["quickfix"] }`.

- [ ] **Step 1: Write failing tests,** with `On`. A script without a `uses` line: the answer to `codeAction` over the
  marked range has one action, kind `quickfix`, `isPreferred`, whose title is the hint of the diagnostic
  (`write before the first statement: uses console`), and whose edit gives the text of `applyFixes` for this one
  diagnostic; positions are UTF-16 units (a line with an emoji in front). An exported function that lacks an effect:
  the same action also changes its callers in this file, since the fix of one mistake has their edits. **No action**
  where a diagnostic has no `fix`: `uses none`, a parameter that takes no such function, a loop that is not shown to
  end (D11, D20); the hint stays in the message. Hover over `load` shows
  `(path: str) -> result<Config, str> uses fs.read`; over a private function without `uses` its inferred effects; over
  `println` those of the catalogue; over `map` no effects; over `show` the limit `'a: refFree`. With `Off`, nothing of
  this appears, and hover is as today.
- [ ] **Step 2: Run tests `test-endo-lsp-strict` and `test-endo-ide`.** Expected: FAIL.
- [ ] **Step 3: Implement.** Hover writes with `declarationOf`, as `--signatures` does. The conversion of positions is
  the one that `publishDiagnostics` uses. If effects are not known, hover shows none rather than "no effects".
- [ ] **Step 4: Run both tests.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(lsp): correct a uses line, and show effects`.

### Task 10b: A computed argument of a built-in command is data

A gate for Task 11: the effects of Task 4b rest on it (`(& cat (path))` is `fs.read` without `console`). So its proof
is a test **through the engine**, not only one of the parsers: the programs `data_*.endo` below run with endo-test.

**The rule (R158, R159).** *One* computed argument of a built-in command is never an option, never `--` and never the
`-` for standard input, as if it stood behind `--`. Computed are `(x)`, also `("-rf")`; `$NAME`; and a word or string
whose first part is computed, as `$"{x}y"` and `~/x`. Written, so possibly an option, is a word that starts with text
of the source, as `-n$"{x}"` or `$"--color={x}"`. Data are also the words of an unquoted `$(…)` or `$NAME` at the
prompt, however many they are, and the names that a pattern matches. **Only `...list`, written as such, passes options
along;** that is its purpose. Braces are text of the source: in `{-,a}`, the `-` is a written one. Programs from
outside get every argument unchanged.

**How arguments travel today** (`42f86df1`). The tree has an expression for each argument and says whether it is a
`pattern`, but not whether it was computed: `("-rf")` and `-rf` are the same node, and a word that has to be computed
earlier becomes a `local`. The code generator keeps one `ArgumentForm` for each argument, the runtime makes
`commands::Argument` of it, and `expandArguments` (Pipeline.cpp) turns all into `std::string`. About twenty parsers in
`src/commands` then compare texts; `parseInlineArgs` is only one of them. **A pattern is safe already:** `expand`
(Patterns.cpp) puts `./` in front of each match that starts with `-`, so also `./-` for a file `-`; that stays, and
needs no mark. **An unquoted `$(…)` or `$NAME` is not:** the parser turns both into a list (`divideExpansion` in
PromptVariables.cpp: `Prompt.words`, and `if … then [] else [$NAME]`), with the same `ArgumentKind::Splat` as a
written `...list`.

**The way chosen.** The lowering wraps such an argument in a call of a new private native,
`Command.data : str -> str`, as `Command.notEmpty` came before it. It does so when it puts the finished node together,
behind everything that moves values, and only for built-in commands. For the lists that the parser makes, there is a
second one, `Command.dataWords : list<str> -> list<str>`; `syntax::ArgumentKind` gets the value `Words` for them, so
that `Splat` means a written `...` only. So version 4 of the tree stays, and a consumer that does not know the rule
can treat both functions as ones that return their argument. Behind the runtime, a type of its own instead of
`std::string` carries the mark, so that no parser that compares texts compiles by accident.

**Files:**
- Ours: `src/runtime/library/Natives.endoi`, `src/frontend/testdata/native-effects.txt`,
  `src/frontend/check/{LoweringNames.hpp,LowererCommand.cpp,LoweringCommand_test.cpp,EffectWalkCommand.cpp,EffectWalkCommand_test.cpp}`,
  `src/frontend/syntax/{Command.hpp,PromptVariables.cpp}` and what else looks at `ArgumentKind`; both names go into
  `CalledFunctions`, otherwise `callBuiltin` does not compile; create
  `src/frontend/check/{RuleOptionValues.cpp,RuleOptionValues_test.cpp}`; `docs/strict/language/command-execution.md`,
  `docs/internals/typed-tree.md` (the table of built-ins, the row "built-in command"),
  `tests-strict/commands/data_*.endo`.
- **The engine's, only with its agreement:** `src/codegen/{Builtins.cpp,CompiledModule.hpp,LoweringCommands.cpp}`,
  `src/runtime/{CommandFunctions.cpp,NativeFunctions.cpp}`, all of `src/commands`,
  `src/shell/engine/PromptCommandsOfShell.*`. Ask it for three things: that `Command.data` and `Command.dataWords` may
  join the natives without a new version of the tree; that `commands::Command` takes `CommandWord`s; and who writes
  this half. Today's shell runs the same commands (`src/shell/builtins/InlineCommands.cpp`), so do it **after the
  switch**; before that, it would need a converter that makes every word a written one.

**Interfaces:**
- Produces:

  ```cpp
  // src/commands/CommandWord.hpp
  /// Split is a data word out of a list that the parser made, as for `$(…)`. It counts as Data everywhere, but the
  /// note about a word that was meant as an option names another way out.
  enum class WordOrigin : std::uint8_t { Written, Data, Split };
  /// An argument of a built-in command.
  struct CommandWord
  {
      std::string text;
      WordOrigin origin = WordOrigin::Written;
      /// @return Whether it can be an option: written, with a `-` in front, and longer than that.
      [[nodiscard]] bool isOption() const noexcept;
      [[nodiscard]] bool isEndOfOptions() const noexcept;   ///< A written `--`.
      [[nodiscard]] bool isStandardInput() const noexcept;  ///< A written `-`.
      /// @return Whether it is this word of the command's own syntax, such as `!` or `(` of `find`: only if written.
      [[nodiscard]] bool is(std::string_view word) const noexcept;
  };
  using Command = int (*)(Context& context, std::span<CommandWord const> arguments);
  // codegen::ArgumentForm gets Data and DataTexts, commands::ArgumentKind gets Data.
  ```

  A command in a job runs as `endo --builtin NAME …`. There the marks travel as the positions of the data words:
  `--builtin=1,3 NAME …`.

**Rules for single commands.** Behind an option that takes a value, a word is that value, whatever its origin:
`& find (dir) -name (p)`, `& head -n (n)`, `& grep -e (p)`, `& kill -s (name) (pid)`. The value itself is checked as
today.

**When a command hands over to the system's program** (found by the engine's session, decided 24 December). A built-in
command that does not know a *written* option runs the system's program of that name, such as `grep -P`, `ls` with a
rare option, or `find`. That program cannot see which words are data. So nothing is handed over if a data word would
mean something else than itself there: one that starts with `-`, also `-` alone; one that starts with `+` for `sort`,
`tail` and `head`; and `!`, `(`, `)`, `,` for `find`. The command fails with exit code 2 before anything has run, and
says that the word comes from a value, and the two ways out: `./-r` for a file, `...([x])` for an option. All other data
words are handed over unchanged. `& grep -P (p) f` with `p = "-r"` and with `p = "a+"` are rows of the tests.

**One border.** A function with `...rest` takes its words as a `list<str>`, which carries no marks. So `ll $(echo -a)`
with `let ll ...args = & ls -l ...args` passes `-a` as an option: its author wrote `...args`. A pattern is safe there
too, since `Prompt.expand` gives `./-a`.

**What changes in the inference of Task 4b** (`canReadTerminal` in EffectWalkCommand.cpp). It agrees on `(x)`, on a
computed start, on `*.txt`, on `{-,a}` and on `...list`. Two things change: a pattern that itself starts with `-`
counts as `Input` there, but is a name; and `$(…)` and `$NAME` count as `...list`. Now such words never are a `-`, but
there can be none of them, and a command without any name still reads the terminal. So they add no name, and behind an
option that takes a value the next word may be that value.

- [ ] **Step 1: Write failing tests.** `LoweringCommand_test.cpp`: `& rm (f)` has
  `(callDirect (builtin "Command.data")` around the value; `& rm -r`, `& rm "-r"`, `& rm $"-{x}"`, `& rm ...fs`,
  `& rm *$"{x}"` and `& git log (f)` have none; `& rm $"{x}y"`, `& rm ("-rf")` and `& rm ~/a` have one; `rm $(x)` and
  `rm $f` at the prompt have `Command.dataWords`; the same if a later argument forces the value into a local. Then
  programs, in `data_*.endo` and in the tests of the commands; the folder is empty but for what the row names:

  | Program | Result |
  |---|---|
  | files `-rf` and `keep`; `let f = "-rf"`, `& rm (f)` | `-rf` is gone, `keep` is there, exit code 0 |
  | the same with `& rm ("-rf")`, with `& rm $"{f}"`, and at the prompt with `rm $f` | the same |
  | a folder `d` with a file; `& rm (f) d` | error: `d` is a folder; it is still there |
  | the same with `& rm ...([f; "d"])` | `d` is gone |
  | a file `-` with the text `a`; `let p = "-"`, `(& cat (p))?`, with `b` as standard input | `a` |
  | the same with `& cat -` | `b` |
  | `& echo ("-n") ("x")`; `& echo -n (x)` with `x = "-e"` | `-n x` and a line break; `-e` without one |
  | a file `t` with the lines `-v` and `x`; `& grep (p) t` with `p = "-v"`; `& grep -e (p) t` | `-v` each |
  | `& head -n (2) (f)`, where the file is called `-3` and has three lines | its first two lines |
  | a folder `-x` with the file `-delete`; `& find (d) -name (n)`, `d = "-x"`, `n = "-delete"` | `-x/-delete`, and the file is still there |
  | `& find . (n)` with `n = "-delete"` or `"!"` | exit code 1, `find: unexpected argument '-delete'`; nothing is deleted |
  | `& kill (s) (pid)` with `s = "-9"` | exit code 1, `kill: '-9' is no process`; no signal is sent, also not to process group 9 |
  | `& kill -s (s) (pid)` with `s = "TERM"` | the process ends |
  | a folder `-`; `& cd (d)` with `d = "-"`; without that folder | in the folder `-`; `cd: cannot change to '-': …`, never `OLDPWD` |
  | `& mkdir (h)`, `h = "--help"` | a folder `--help`, no help |
  | `& ls (flag)`, `flag = "-l"`, no such file | exit code as for any missing file, today's message and the note below |
  | `& ls ...([flag])` | the long list |
  | files `-rf` and `keep` and a folder `d`; `rm *` | error for `d`, which is still there; `-rf` and `keep` are gone |
  | the same at the prompt with `rm $(ls)`; and with `rm -r $(ls)` | the same; all three are gone |
  | a file `-` with `a`, a file `b` with `b`; `cat *`, with `c` as standard input | `a`, `b`, and no `c` |
  | the same with `cat $(ls)`; with `cat {-,b}` | `a`, `b`; `c`, `b`: the `-` is written |
  | `echo *` with a file `-n` | `./-n` and a line break, as today |
  | `ls $(echo -l)` at the prompt, no such file | the error for the file `-l` and the note below |
  | `ls ...(split " " $(echo -l))` | the long list |
  | `rm $f` with `f` empty | exit code 1, `rm: missing operand`, as today: no argument |
  | `rm (f) &` at the prompt, as a job, with `f = "-rf"` and `keep` | as the first row |
  | `& sh -c (code)`, `& git log (f)` with `f = "--oneline"` | passed on unchanged |

  **The note** is written once, where every command is run, not in each: if a command has written an error and one of
  its data words starts with `-` and is longer than that:
  `ls: '-l' comes from a value, so it is no option; to pass options, write ...(["-l"])`. For words of a list that the
  parser made (`DataTexts`), the end is `to pass options from $(…), write ...(split " " $(…))`. A command without an
  error gets none.

  `EffectWalkCommand_test.cpp`, the rows that change or are new; the last four are typed lines:

  | Program | Effects |
  |---|---|
  | `(& cat -*)` | `fs.read`; before: `console, fs.read` |
  | `(& cat {-,a} b.txt)`; `(& cat ...paths)` | `console, fs.read` each, as before |
  | `(& cat $(ls) a.txt)`; `(& cat $f a.txt)` | `fs.read`; before: `console, fs.read` (and `process` or `env` for what stands in `$`, if it has that) |
  | `(& cat $(ls))` | `console, fs.read`: there may be no word |
  | `(& head -n $(echo 5) a.txt)` | `console, fs.read`: without a word, `a.txt` is the number |
  | `(& cat -- $(ls) a.txt)` | `fs.read` |

  `RuleOptionValues_test.cpp`: `endo check` and the editor warn where the text is known,
  `'-l' is passed to 'ls' as a name, not as an option`, hint `write it as a word: ls -l; or pass a list: ...(["-l"])`:
  for `& ls ("-l")`, for `& kill (-9) (pid)`, and for `& ls (flag)` with `let flag = "-l"`. No warning behind `--`,
  behind a word that starts with `-` and could take a value, for `echo`, for a program from outside, or where the text
  is not known.
- [ ] **Step 2: Run tests `test-endo-frontend`, `test-endo-commands` and `ctest -R '^endo-test-strict'`.** Expected:
  FAIL.
- [ ] **Step 3: The native first,** as a commit of its own: `Natives.endoi`, `Builtins.cpp` and `NativeFunctions.cpp`,
  where it returns its argument. Nothing changes yet.
- [ ] **Step 4: The commands.** Change the type and mend what no longer compiles. No parser reads
  `text.starts_with('-')` afterwards: a test looks for that in `src/commands` and names the exceptions (values such as
  `-size -100k`, `parseSignalSpec`). Messages show `text`.
- [ ] **Step 5: The lowering, the warning and the pages.** `command-execution.md` replaces "can still be taken for an
  option" by the rule, shows `...options`, and says what stays a **risk**: a program from outside gets a value such as
  `--output=/etc/x` as it is, so write `--` in front, as in `& git log -- (file)`, if the program knows it.
- [ ] **Step 6: Run the tests of step 2, `test-endo-engine`, `test-endo-prompt` and `test-endo-codegen`.** Expected:
  PASS.
- [ ] **Step 7: Commit** `feat(commands): a computed argument is never an option`.

### Task 11: Convert the programs and turn the errors on

**Gates.** All of them on the main line before step 7; steps 1 to 6 can be prepared on a branch.

| Gate | Why |
|---|---|
| the switch, with the prompt front end | the files have their final places |
| Tasks 2 and 3 (`effects/task-2`), and step 1 of Task 8 | closing a value in an arm counts exactly, also in generic local functions |
| the rounds `effects/fix-6`, `fix-7` and the one for Task 9 | R167, R169 and R170; a `let mut` of another module has `state`; `--fix` never leaves the folder that was given |
| Tasks 7, 8 and 10 | the default turns on in `endo check`, at the prompt and in the editor at once |
| **Task 10b**, with its test through the engine | otherwise a computed `-` makes `cat` or `sort` read the terminal although the program declares no `console` |
| the engine's session agrees | it owns the tests in `src/program`, `src/shell/engine` and `src/endo-test`, and has to know that `CheckResult::notChecked` is gone and that `decreases` left the tree's `notChecked` |

**Files:** Modify `src/frontend/check/EffectRules.hpp` (the constant); the `.endo` files in `tests-strict/` and
`data/strict/` (after the switch: where it has put them), but not `module/signature_*.endo` and `errors/owner_*.endo`,
which have their lines; the samples in `docs/strict/language/` and `docs/migration.md`; every C++ test that holds
programs. Create `tests-strict/effects/*.endo`, `tests-strict/errors/effect_*.endo`,
`src/frontend/check/EffectCorpus_test.cpp`, `src/frontend/testdata/effect-exceptions.txt`,
`src/frontend/check/TestFixes.hpp`. Nobody else touches these files while this task runs.

- [ ] **Step 0: What all parts of a program share has `state`** (decided by the owner on 24 December, rule E8 of the
  [design of ownership and threads](../specs/2026-12-24-ownership-and-threads-design.md)). `cd`, `export`, `set` and
  `unset` in `BuiltinCommands`, `Env.set` in `Natives.endoi`, and `let export` (`exportVariable()`) have `state` beside
  `env`, since all parts of a program share the working directory and the environment. An assignment to a
  `let export mut` has both as well; today `assign()` counts only the use of the variable and loses `env`. Test first,
  one row each, and `uses process` does not cover it (R153). The tables of Task 1, `native-effects.txt`,
  `BuiltinCommands_test.cpp` and the row for `let export` in `EffectRules_test.cpp` change with it. By a text search
  17 programs of `tests-strict` need the word (13 in `export/`), and five samples: `builtins.md` (2),
  `command-execution.md`, `variables-and-bindings.md`, `configuration.md`.
- [ ] **Step 1: Run the tool,** not hands, and in this order, each step without an error before the next, so that
  nothing rests on a promise that still changes:
  1. **The library.** `endo-write-limits` compares `Prelude.endo` and `Seq.endo` with their heads in each build; they
     lack nothing today.
  2. **Modules:** `endo check --fix` for `data/strict/stdlib`, `SshHosts.endo` and the other modules beside completers
     and tests. Modules that a test holds behind `# aux-file:` are out of its reach: by hand.
  3. **Scripts, completers, examples and tests:** `endo check --fix tests-strict data/strict`. On a copy, Task 7
     corrected 156 of 1,865 files, before R167 and R169.
- [ ] **Step 2: Look at the difference.** Expected: `state` for a `ref` in a record, and for a `let mut` or `ref` of a
  script that one of its functions or properties uses (`docs/mutable.endo`, `docs/property.endo`); `diverge` only
  where something is called that declares it, as `Seq.take`; lines that become shorter. A changed line that you cannot
  explain from the tables of Tasks 4a to 6 is a mistake of the checker: fix it there, with a unit test. A file in
  `errors/` keeps its one mistake: `--fix` does nothing in a file with another error, so add its line by hand if the
  test needs it.
- [ ] **Step 3: By hand,** what no tool decides:
  - **The five programs whose ending is not shown** (R169). `uses process, diverge` at
    `control-flow/stmt_while_basic_4.endo` (R170). `uses diverge` as the line of
    `control-flow/stmt_while_basic_3.endo` (`while false`) and `control-flow/stmt_while_basic_5.endo` (`while true`
    with `break`); at `steps` in `docs/while_loop.endo` (Collatz) and at `count` in
    `functions/function_recursive_with_capture.endo` (its step is a name). Then `--fix` once more: it adds `diverge`
    to the line of the two scripts that call these.
  - Scripts with `process` and a loop or recursion of their own that is not shown to end (R170): `endo check` names
    them.
  - `gcd` in `examples/recursion.endo`: `decreases b`.
  - `docs/lazy_values.endo`, whose `lazy` prints: a pure body, and the page loses its excuse.
  - Every other mismatch and every `uses none` that is wrong (D20), and samples on the pages.
- [ ] **Step 4: The programs inside C++ tests,** well over a hundred: `Program_test.cpp`, `IsolineRunner_test.cpp`,
  `Checker_test.cpp`, `Analysis_test.cpp`, `StrictLspServer_test.cpp`, `ide/Completion_test.cpp`, `CtrlC_test.cpp`,
  `CheckCommand_test.cpp`, `prompt/{PromptFeed,SessionFile}_test.cpp`,
  `shell/engine/{Engine,SessionFiles,ShippedCompleters,StrictLineLanguage}_test.cpp`, and whatever else step 7 shows.
  In this order: `TestFixes.hpp` has `std::string withEffects(std::string source)`, which applies `applyFixes` until
  nothing changes, at most ten times, for tests that name no lines; a `uses` line by hand where lines count or where
  only a person may write it; `EffectChecks::Off` only where the test is about something else and a line would hide
  it.
- [ ] **Step 5: A check that does not depend on our tables** (`EffectCorpus_test.cpp`). `EffectInference_test.cpp` has
  a first form for the programs of `tests/` without imports. This one takes each script of the corpus with its
  modules, and collects every built-in function, command and imported function that is *mentioned* in code reachable
  by name from its top-level code, with the effects at its `val`, in `BuiltinCommands` or in its head. All of them
  have to be in `withImplied(CheckResult::effects)`. Exceptions stand in `effect-exceptions.txt`: file, effect,
  reason, as for a function that is mentioned and never called. It is coarse on purpose: it finds a lost effect that
  no row foresaw. Each exception is looked at by the reviewer.
- [ ] **Step 6: Write new tests.** In `effects/`: ten programs that run, one each for a callback, a partial
  application, a returned closure, a local `ref`, a pipeline with a function stage, `uses diverge`, structural
  recursion through `map`, mutual recursion over a tree, a module with declared effects, `uses process` that covers
  the rest. In `errors/`: one for each text of `EffectMessages.cpp` that a file can show, with the text as built;
  among them `uses process` beside a loop that counts the wrong way, and `show r` for a `ref`.
- [ ] **Step 7: Set `DefaultEffectChecks` to `EffectChecks::On`** in the same commit as the converted programs, never
  in one before. Write the `skipped.txt` lists anew (`endo-test --dir tests-strict --write-skipped`). The gate is
  **all of `ctest --preset clang-debug`**: the constant is the default of every program that checks. Expected: PASS.
- [ ] **Step 8: Commit** `feat(frontend): effects and endings are checked in every file`.

### Task 12: Pages, and everything once

**Files:** Create `docs/strict/language/effects.md` with samples in `tests-strict/docs/`. Modify `functions.md`,
`control-flow.md`, `index.md`, `lazy-evaluation.md`, `type-system.md`, `grammar.md` in that folder; in `check.md`
(Task 7) and `modules-and-imports.md` (Task 9) only what the turned-on checks make wrong; `docs/migration.md`,
`mkdocs.yml`, `ROADMAP-Language.md`, `ROADMAP.md`, `AGENT.md` (component map). The spec is corrected already.

- [ ] **Step 1: Write `effects.md`:** the table of effects with an example each; what a script, a module, a function
  and a typed line declare; functions as parameters, returned and stored; `ref`; what ends by itself (the table of
  Task 5a, in words) and what to write otherwise; completers; what `uses process` means, honestly: everything but the
  `state` of this program and one's own endless loops (D7); what `--fix` corrects and what it leaves to a person (D11,
  D20); why `show r` is refused for a `ref`, and `'a: refFree` in a signature (D21). Remove what is said about effects
  and endings that are not checked yet (`functions.md`, `control-flow.md`, `lazy-evaluation.md`, `check.md`).
- [ ] **Step 2: Run everything:** `ctest --preset clang-debug`, the same with `clang-debug-agent`, a build with
  sanitizers, clang-tidy as CI does. Expected: the baseline of the main line plus the new tests.
- [ ] **Step 3: Time:** `endo check` over `tests-strict` and the start of `endo -c 'println 1'`, Release, each against
  the state before Task 1; report both. More than 10 % slower needs a reason or a fix.
- [ ] **Step 4: Final review** of the whole branch, with the Review Focus as its first questions.
- [ ] **Step 5: Commit** `docs: effects, endings and what endo check says about them`.

### Task 13: Version 5 of the tree (after the switch, last)

**Do not start before** the switch is on the main line and the `endo-isoline` session has agreed to the text of Step
1.

**Files:** Modify `docs/internals/typed-tree.md`,
`src/typedtree/{Tree.hpp,TextForms.hpp,TextReader.cpp,TextWriter.cpp,ValidatorDeclarations.cpp}` with their tests and
one golden file, `src/frontend/check/{LowererTop.cpp,LowererFunction.cpp,Lowering.*}`. The lowering reads
`TypedFile::effects`

**Interfaces:**
- Produces: `struct TreeEffects { EffectSet own; std::vector<uint32_t> ofParameters; };` and
  `std::optional<TreeEffects> effects` in the tree's function binding and in `Main`.
- Text form, optional in both places, directly in front of `(notChecked …)`: `(effects "net" "console" (of 0))`.
  `(effects)` says that there are none; without the clause, nothing is known: so it is left out if
  `TypedFile::effects` is empty, as in the trees of the library and with the checks off. The order is that of the
  table in the document.

- [ ] **Step 1: Write the document,** version 5 for every kind of tree: the clause; that `main` has everything the
  file does when it runs, with what it calls, and in a module what its top-level code does, apart from its functions;
  that the set is the one that was inferred, and that `process` implies all others but `state`; that a consumer may
  ignore the clause; that types do not carry effects, and why (D17); that `refFree` (D21) is no restriction of a
  generic in the tree, since it is checked before. Versions 3 and 4 can still be read. Send it to the engine's session
  and wait for its agreement. The list of effects in the document has eleven names if Task 4 of
  [stage (a)](2026-12-24-ownership-stage-a.md) is on the main line by then: `gc` stands last, behind `diverge`, and
  `process` implies neither `state` nor `gc`.
- [ ] **Step 2: Write failing tests:** the text form both ways; `(effects "disk")` gives `unknown effect 'disk'`; a
  parameter number that does not exist; every golden tree of version 4 reads as before; the tree of `println (inc 41)`
  has `(effects "console")` in `main` and `(effects)` in `inc`; a typed line's tree has the set of
  `PromptPart::effects`.
- [ ] **Step 3: Run tests `test-endo-typedtree` and `test-endo-frontend`.** Expected: FAIL.
- [ ] **Step 4: Implement.** The validator checks names, order and numbers, nothing else.
- [ ] **Step 5: Run both tests and `test-endo-codegen`.** Expected: PASS without a change in `src/codegen`; if the
  engine has to change, that is its own pull request, and lands first.
- [ ] **Step 6: Commit** `feat(typedtree): version 5, with the effects of functions and files`.

## Left for later plans

- 1.3: contracts, conditions, lemmas, and that clauses are pure and end; the warning for a pure function that returns
  `unit`; proving `WaitsForProof`, and until then the check at run time with a mark `measure`; clauses in the grammar
  of `.endoi`; `--forbid`.
- A plan with the engine: structured data with a type in files (D16); refusing an effect to a whole program
  (`endo --deny net file.endo`), for which `CheckResult::effects` is enough.
- Designs of the owner's new direction: limits for effects and imports (D18), lending and other kinds of owned values
  (D19), threads, floats without not-a-number.
- Not planned: a finer analysis of `ref` (D9), values that a function keeps or finishes for its caller (Task 3);
  measures such as `n / 2` and `a % b` without a `decreases`, which can come with 1.3.
