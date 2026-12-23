# Runtime and Code Generator: Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Run every typed tree of version 1 on Isoline: `src/codegen/` turns a tree into a module, `src/runtime/` links and runs it.

**Architecture:** The code generator builds an `isoline::binary::Module` straight from the tree; there is no intermediate form of our own. A fixed runtime module, written in WebAssembly text and assembled when Endo is built, holds shared types, exceptions, and what Endo cannot express. A `Session` owns one Isoline store, links modules into it and turns every way a call can end into a value.

**Tech Stack:** C++23, Isoline (`binary::Module`, `encodeModule`, `api::Store`, `text::compileText`), `endo::typedtree`, Catch2.

**Spec:** `docs/superpowers/specs/2026-12-22-isoline-runtime-design.md` (steps 4 and 5) and `docs/internals/typed-tree.md`, version 1. Where this plan and the tree document differ, the document wins.

## Global Constraints

- `src/codegen/` and `src/runtime/` include nothing from `src/CoreVM/` or `src/endo-language/`. `src/codegen/` knows nothing about files, processes or the shell.
- `src/CoreVM/`, today's code generator and the shell stay as they are. `endo` does not use the new code yet.
- No workarounds for Isoline: a defect or missing feature is fixed there and the pin is moved.
- Every mark that is not `proven` gets its check. A tree with a non-empty `notChecked` list is refused with a message naming the function.
- Calls that build a list or string are never dropped. Nested `concat` and `append` that are direct arguments of each other may be merged.
- Everything that can fail returns `std::expected`. Host functions are `noexcept`.
- **Short test cycles** (owner): build and run only the target a task touches; CI runs the rest.
- `AGENT.md` applies: no C-style loops, Doxygen on public declarations, `CamelCase` constants, no `NOLINT`, tables instead of repeated branches, dependencies injected, `clang-format`.
- Commits end with `Signed-off-by: Christian Parpart <christian@parpart.family>`.

## Review Focus

1. **Deep structures:** a list of 1,000,000 elements must be built, compared, printed and collected without running out of stack. Tasks 6 and 8.
2. **Text that is not ASCII:** lengths, comparison and quoting of `"ü€😀"`, and quoting of control characters. Tasks 5 and 8.
3. **The edges of number types:** smallest `i64` divided by -1, `u64` above the largest `i64`, converting `nan`, printing `-0.0` and `1e16`. Task 3.
4. **Leaving in the middle:** `break`, `continue` and `exitWith` out of nested loops, blocks with cleanup and `finally`, each cleanup running once and in reverse order. Task 10.
5. **`[]` where something could be missing:** it is a null reference. A `lazy` whose value is `[]` runs once, and a `seq` that yields `[]` goes on. Tasks 11 and 12.

## How values look

| Tree type | WebAssembly, type known | In a generic position: `(ref null eq)` |
|---|---|---|
| `bool`, `i8`…`i32`, `u8`…`u32` | `i32`, kept sign- or zero-extended | box of its own type |
| `i64`, `u64`, `f32`, `f64` | `i64`, `i64`, `f32`, `f64` | box of its own type |
| `unit` | no value | the unit constant |
| `str` | `(ref $string)`, a type of its own: `(array (mut i8))` | same |
| `list` | `(ref null $cell)`; empty is null | same; null always means the empty list, never "absent" |
| `option`, `result`, tuple | struct: descriptor, then generic fields | same |
| declared record, union case | struct: descriptor, then fields | same |
| function | `(ref $function)`: arity, code, then captures | same |
| `ref`, `lazy`, `seq` | struct with generic content | same |
| `bigint` | `(ref $bigint)`: sign, `(array (mut i32))` | same |
| `Size`, `TimeSpan`, `DateTime` | `i64` | box of its own type |
| other opaque types | struct: descriptor, `i32` number in a table of the host | same |

- **Only fields of declared records and unions whose declared type is a number type are unboxed.** Every other field is `(ref null eq)` and cast when read. So a layout never depends on type arguments, generic code reads what other code wrote, and no declaration's struct refers to another's: each is a recursion group of its own.
- Cases of one shape are the same WebAssembly type. A case is told by the case number in its descriptor, never by `ref.test`.
- A `$descriptor` holds: kind, type name, case name, case number, field names, and `unpack`, a function that returns an object's fields as an array of generic values. The module that declares a type creates its descriptors and exports them; others import them. Nothing compares descriptors by identity.
- `compare` has no shortcut for identical objects, because `nan` inside makes a value unequal to itself.

**Functions.** Every function has a typed entry. A function that is exported, used as a value or used in a `partial` also has a generic entry, `(func (param (ref $function) (ref null eq)…) (result (ref null eq)))`, one signature per number of arguments from 1 to 8; more go through an array.

**Result form.** WebAssembly allows a tail call only between functions with the same result type. A function returns its result in generic form if its body has a tail call that is indirect, that goes to an import, or that goes to a function in generic form; this is a fixpoint over the module. Exports are `name` (typed result, a wrapper if needed), `name#generic` (generic result) and `name#object` (the function as a value). A tail call to an import uses `name#generic`, any other call `name`. So no wrapper is ever on the stack below a tail call.

**Asking for Ctrl-C.** The countdown lives in the runtime module and is cached in a local during loops, as the trial did it. It is also decreased in every generic entry, in the routine for differing argument counts, and in the typed entry of every function that mentions itself or belongs to a `(group k)`. A program can only run forever through one of these. The six rules in
`docs/superpowers/specs/2026-12-22-isoline-trial-results.md`, "Rules for stopping", are binding.

**Leaving a scope with cleanup.** Every way out, jumps included, first leaves the scope's `try_table` and records in a local what is to happen afterwards. Then the cleanup runs, once and in one place, and a dispatch on that local goes on. So a cleanup that fails is never caught by its own scope.

**Sequences.** The body becomes a function `next` over a frame, an object that holds every local of the body, loop positions and the inner sequence of a `yieldAll`. Statements that contain a `yield` are cut into numbered segments; the frame keeps the number of the next one. Everything else is compiled as usual. For that, all lowering reaches locals through `LocalStorage`, which is a WebAssembly local, a frame slot or a global. `yield` stands only in statement position: in a `block`, a branch of `if`, the body of a `match` arm or of a loop, and not under `tryWith`, `tryFinally` or a `block` with cleanup. The tree document is to say so (asked of the language session); until then other places are a `CompileError`.

## Files

| Path | Responsibility |
|---|---|
| `src/runtime/module/runtime.wat` | The runtime module |
| `src/runtime/module/Assemble.cpp` | Build tool: text to a C++ source with the bytes |
| `src/runtime/Session.{hpp,cpp}` | Store, linking, calls, outcomes |
| `src/runtime/HostFunctions.{hpp,cpp}` | Host functions of tree version 1 |
| `src/codegen/Builtins.{hpp,cpp}` | The table of built-ins: name, where it is implemented, name of the import, marks |
| `src/runtime/Bigint.{hpp,cpp}` | Arithmetic on digits, without Isoline types |
| `src/codegen/CompiledModule.hpp` | What the compiler hands to the session |
| `src/codegen/{ModuleBuilder,FunctionBuilder,RuntimeTypes}.{hpp,cpp}` | A module under construction; its functions; the shared types |
| `src/codegen/{Representation,Lowering,Compiler}.{hpp,cpp}` | Value types and boxing; shared state of all lowering; entry point |
| `src/codegen/Lowering{Numbers,Control,Data,Patterns,Functions,Cleanup,Sequences}.cpp` | One group of nodes each |
| `tests-trees/` | Hand-written trees with what they are expected to do |

## Interfaces used throughout

```cpp
namespace endo::codegen
{
struct SourcePosition { uint32_t function; uint32_t instruction; typedtree::SourceRange range; };
struct LocalName { uint32_t function; uint32_t local; std::string name; };
struct CompiledModule
{
    std::string name;                                  ///< The module's name; empty for a script.
    std::string file;                                  ///< The file name, for messages.
    std::vector<std::byte> bytes;
    std::vector<SourcePosition> positions;             ///< Ordered by function and instruction.
    std::vector<LocalName> localNames;                 ///< Invented locals are left out.
    std::vector<typedtree::Mark> marks;                ///< By number, for failure messages.
};
struct CompileError { std::string message; std::optional<typedtree::SourceRange> range; };
/// Compiles one tree. @p proofs says which marks are proven.
[[nodiscard]] std::expected<CompiledModule, CompileError> compile(typedtree::Tree const& tree,
                                                                  typedtree::ProofTable const& proofs);
}

namespace endo::runtime
{
struct Completed {};
struct Failure { std::string file; typedtree::MarkKind kind; typedtree::SourceRange range; };
struct Exited { int code; };
struct Cancelled {};
struct Abandoned { std::string reason; };              ///< A trap: out of memory or stack, or cleanup abandoned.
using Ending = std::variant<Completed, Failure, Exited, Cancelled, Abandoned>;

class Session                                          // one store; movable, not copyable
{
  public:
    [[nodiscard]] static std::expected<Session, std::string> create(SessionOptions const& options, Host& host);
    /// Links a module whose imports are all loaded, and runs its `main`.
    [[nodiscard]] std::expected<Ending, std::string> run(codegen::CompiledModule module);
};
}
```

`Host` is an abstract class with `write(Stream, std::string_view)` and `pollInterrupt(InterruptPhase) -> InterruptAnswer`, and grows with
later plans. `SessionOptions` holds the engine (compiled by default, else the interpreter), the limits (`maxInstances` 1,000,000), and
`collectAtHostCalls`, which tests use to find handles left behind. The session gives every module a number, which the module imports as
a constant; the exception `failure` carries module and mark.

**Test trees.** `tests-trees/<name>.tree`, or a folder with several trees and an `order` file. Comment lines at the top say what is expected:
`; expect: <line>`, `; expect-error-output: <line>`, `; expect-exit: <code>`, `; expect-failure: <file> <mark kind> <range>`,
`; expect-compile-error: <text>`, `; proven: <mark numbers>`, `; interrupts: <answers of the host, in order>`. Every tree runs on both
engines, and once more with `collectAtHostCalls`.

---

### Task 1: The runtime module and its build tool

**Files:** Create `src/runtime/module/{runtime.wat,Assemble.cpp}`; modify `src/runtime/CMakeLists.txt`.

- [ ] **Step 1: Write the failing test** `RuntimeModule.loads`: the embedded bytes load on both engines and export `enter`, `recover` and the three tags.
- [ ] **Step 2: Implement.** `Assemble` links `isoline::text` and writes a C++ source with a `std::array<std::byte, N>`, in lines short enough for MSVC. When cross-compiling, CMake takes the tool from `ENDO_HOST_TOOLS_DIR` and says how to build it if the variable is missing. The module starts with exceptions, `enter`, `check`, `cleaned` and `recover` from `trial/Stopping.cpp` on branch `trial/isoline-values`, last commit `debc84d7`, changed to follow all six rules for stopping; the trial does not yet follow the fourth. `failure` has two parameters: module and mark. `enter` takes a function reference, not an index into a table of fixed size.
- [ ] **Step 3: Run** `test-endo-runtime`, commit `feat(runtime): add the runtime module`.

### Task 2: Sessions and endings

**Files:** Create `src/codegen/CompiledModule.hpp`, `src/runtime/{Session,HostFunctions}.{hpp,cpp}`, `src/runtime/Session_test.cpp`. Library `endo-runtime`.

- [ ] **Step 1: Write failing tests** with modules in WebAssembly text:

  | Test | Expected |
  |---|---|
  | `Session.normal_end` | `Completed` |
  | `Session.failure_names_file_and_mark` | with two modules loaded, `Failure` names the right file, kind and range |
  | `Session.exit_code` | `Exited{3}` |
  | `Session.interrupt_ends_a_loop` | `Cancelled`, after the cleanup has written its line |
  | `Session.interrupt_during_cleanup` | the answers as in the trial |
  | `Session.usable_after_a_trap` | `Abandoned`, then `Completed` |
  | `Session.modules_share_types` | a list built by one module is added up by another |

- [ ] **Step 2: Implement, run, commit** `feat(runtime): add sessions on Isoline`.

### Task 3: Module and function builders

**Files:** Create `src/codegen/{ModuleBuilder,FunctionBuilder,RuntimeTypes}.{hpp,cpp}`, `src/codegen/Builder_test.cpp`, `src/codegen/CMakeLists.txt`.

**Interfaces:** Produces `ModuleBuilder::{internType, importFunction, importGlobal, addFunction, addGlobal, exportAs, finish}` and `FunctionBuilder::{local, emit, block, loop, ifElse, tryTable, branch, at(SourceRange)}`. Labels are objects, not depths; the builder computes depths, `endIndex` and `elseIndex`. `RuntimeTypes` takes the shared types from the decoded runtime module, so that they are written down once.

- [ ] **Step 1: Write failing tests:** a loop with a nested block and branches to both returns the right number; interning a function type twice gives one index; every instruction has the range that was set last; a cell passes between a built module and the runtime module; a `try_table` with a branch out of it.
- [ ] **Step 2: Implement, run** `test-endo-codegen`, commit `feat(codegen): add module and function builders`.

### Task 4: Numbers, direct calls and the test trees

**Files:** Create `src/codegen/{Compiler,Representation,Lowering}.{hpp,cpp}`, `LoweringNumbers.cpp`, `src/codegen/Builtins.{hpp,cpp}`, `src/codegen/Trees_test.cpp`, `tests-trees/`.

- [ ] **Step 1: Write failing trees:** `inc` prints `42`. `int`, `float`, `bool`; `arith` with all operators on `i8`, `u8`, `i64`, `u64`, `f32`, `f64`, `mod` and `pow` on floats included; `negate`; `compare`; `and`, `or`, `not`; `convert` between all pairs; `println` of every simple type, with the inputs of Review Focus 3; the built-ins `shiftLeft` and `shiftRight` with their marks. Each of `overflow`, `divisionByZero`, `narrowing`, `shiftAmount`, `negativeExponent` and `unreachable` has a tree in which its check fails and one where it is `proven` and unchecked. A function with a `notChecked` clause is refused with a message naming it.
- [ ] **Step 2: Implement.** `Lowering.hpp` has `LocalStorage` from the start. Checked `i64` `add` and `sub` use the sign rule, `u64` a comparison, `mul` the high half through a helper in the runtime module; smaller types compute in `i64` and compare. `pow` multiplies with a check each time. Float `mod` and `pow`, and the shortest digits of a float (`std::to_chars`, one function for each width), are host functions. A built-in with marks gets the numbers of the marks as extra arguments.
- [ ] **Step 3: Run, commit** `feat(codegen): compile numbers and direct calls`.

### Task 5: Control flow and top-level values

**Files:** Create `src/codegen/LoweringControl.cpp`, trees.

- [ ] **Step 1: Write failing trees:** `block`, `let`, mutable locals, `assign` to a local and to a top-level value, `if`, `while`, `forRange` in both directions, with step 0 and ending at the largest `i64`, `break` and `continue` in nested loops, `initTopLevel` between two `println`, private bindings, a tree of kind `session`, strings with `concat` nested three deep that builds one string, `codepoint_length`, `byte_length` and `println` of `"ü€😀"`, an endless loop and an endless recursion ended by an interrupt.
- [ ] **Step 2: Implement, run, commit** `feat(codegen): compile control flow and strings`.

### Task 6: Lists, tuples, records and unions

**Files:** Create `src/codegen/LoweringData.cpp`, trees; modify `Representation.cpp`.

- [ ] **Step 1: Write failing trees:** boxing through a generic identity function for every type; `list`, `tuple`, `record` with fields written out of order, `updateRecord`, `case`, `field` on a record and on a union, `index` with its mark, `forList`, `append`, `range`; a list of 1,000,000 elements built and counted; a generic `fst` on `(i64, str)`, and generic functions over `option<i64>` and over a record with a field of a type variable.
- [ ] **Step 2: Implement, run, commit** `feat(codegen): compile data`.

### Task 7: Patterns

**Files:** Create `src/codegen/LoweringPatterns.cpp`, trees.

- [ ] **Step 1: Write failing trees** for every pattern kind, nested three deep, with guards, an `or` whose guard fails, `as`, and literals of every type.
- [ ] **Step 2: Implement.** Arms are tried in order. A `match` on a union with more than four cases branches on the case number first. A pattern reads and casts each value once.
- [ ] **Step 3: Run, commit** `feat(codegen): compile patterns`.

### Task 8: Printing and comparing any value

**Files:** Modify `runtime.wat`; create trees.

- [ ] **Step 1: Write failing trees:** every row of the document's printing table that needs no later task, `Size`, `TimeSpan` and `DateTime` with all its examples; quoting of control characters inside a list; `compare` with every operator and type it allows, `[nan] = [nan]` included; lists of 1,000,000 elements compared and printed.
- [ ] **Step 2: Implement** in the runtime module, over descriptors, with an explicit stack instead of recursion.
- [ ] **Step 3: Run, commit** `feat(runtime): print and compare any value`.

### Task 9: Functions as values

**Files:** Create `src/codegen/LoweringFunctions.cpp`, trees.

- [ ] **Step 1: Write failing trees:** lambdas with captures, nested lambdas, `builtin` as a value, `partial` of a function and of a built-in with every number of arguments missing, `callIndirect` with too few, exact and too many arguments, `counter` from the design (prints 1, 2, 3), `letRec` with two functions that call each other, `unit` as argument and result of a function value, functions with 9 parameters; 10,000,000 tail calls direct, indirect with a number as result, and between functions of different result form; a function that calls itself forever through a `ref`, ended by an interrupt.
- [ ] **Step 2: Implement, run, commit** `feat(codegen): compile function values`.

### Task 10: Early exits and cleanup

**Files:** Create `src/codegen/LoweringCleanup.cpp`, trees.

- [ ] **Step 1: Write failing trees** for every pair of a way out (normal end, `break`, `continue`, `exitWith` to a `tryWith` and to the function, `failure` in the body and in a called function, `exit`, interrupt) and a scope (`block` with two resources, `tryFinally`, both nested); a `break` out of a block whose closing function fails a check, with one line of cleanup and `Failure`; a resource not yet bound; a closing function that returns an `Error`; a `failure` inside cleanup with and without one under way; `exitWith` in `main`; cleanup of `main`.
- [ ] **Step 2: Implement, run, commit** `feat(codegen): compile cleanup and early exits`.

### Task 11: `ref` and `lazy`

- [ ] **Step 1: Write failing trees:** `newRef`, `readRef`, `writeRef`, a `ref` that contains itself printed, a generic function over `ref<i64>`; a `lazy` forced twice whose body runs once (a test function counts), one whose value is `[]`, and one whose check fails each time it is forced.
- [ ] **Step 2: Implement, run, commit** `feat(codegen): compile refs and lazy values`.

### Task 12: Sequences

**Files:** Create `src/codegen/LoweringSequences.cpp`, trees.

- [ ] **Step 1: Write failing trees:** `yield` in nested loops of every kind, `if` and `match` with pattern variables used after the `yield`; `yieldAll` of a list and of a `seq`; a `seq` that yields `[]`; an endless `seq` of which `forSeq` takes five; two traversals of one `seq`, one after the other and interleaved; a body that loops forever without a `yield`, ended by an interrupt; the refused places of `yield`.
- [ ] **Step 2: Implement** as described above, **run, commit** `feat(codegen): compile sequences`.

### Task 13: `bigint`

**Files:** Create `src/runtime/Bigint.{hpp,cpp}`, `src/runtime/Bigint_test.cpp`, trees; modify `HostFunctions.cpp`, `LoweringNumbers.cpp`, `runtime.wat`.

- [ ] **Step 1: Write failing tests:** the operators, `pow`, comparison, conversion from and to every number type, and decimal text, with values around 2^31, 2^63 and 2^64 and with 1,000 digits; `div` and `mod` with all sign combinations.
- [ ] **Step 2: Implement** on `std::span<uint32_t const>`, base 2^32, schoolbook algorithms. Digits cross through the bulk access of `isoline::api::Store`, which copies elements of 32 bits.
- [ ] **Step 3: Run, commit** `feat(runtime): add unlimited integers`.

### Task 14: Several modules

**Files:** Modify `Compiler.cpp`, `Session.cpp`; create folders of trees.

- [ ] **Step 1: Write failing tests:** modules that share a generic function, a record type and its descriptor; `partial` of an import; a tail call to an imported function that calls back through a function value, 10,000,000 rounds; initialisation once, in the order the document gives; 100 modules one after another, each using values of earlier ones; a missing import gives an error that names it.
- [ ] **Step 2: Implement, run, commit** `feat(runtime): link modules`.

### Task 15: The library

- [ ] **Step 1: Write the failing test:** the built-ins of the catalogue are exactly those of `Builtins.cpp`, each implemented as Endo code from `src/runtime/library/`, in `runtime.wat` or as a host function; `args`, `Env.set` and `exit` included.
- [ ] **Step 2: Implement.** The library is compiled when Endo is built, by a tool made of checker and compiler, with the same rule for cross-compiling as in Task 1.
- [ ] **Step 3: Run, commit** `feat(runtime): add the library`.

### Task 16: Running strict files

**Files:** Modify `src/endo-test/TestExecutor.cpp` (new mode `isoline`), `src/endo-test/CMakeLists.txt`; create `docs/internals/runtime.md`.

- [ ] **Step 1: Write the failing test:** `tests-strict/` files with `# mode: check` and an `# expect:` line also run on Isoline and print it.
- [ ] **Step 2: Implement** the mode with the checker, `compile` and a `Session`. Files whose tree has `notChecked` clauses are skipped with that reason.
- [ ] **Step 3: Compare speed** with CoreVM on the programs of `examples/` that both languages can express, in Release, on a quiet machine. No program may be noticeably slower; record the numbers in `docs/internals/runtime.md`.
- [ ] **Step 4: Run, commit** `feat(endo-test): run strict tests on Isoline`.

## Order and dependencies

- The work starts on branch `feature/isoline-codegen`, from the branch that adds Isoline, with `feature/strict-front-end` merged in for `src/typedtree`. Nothing goes to master before the typed tree is there.
- Task 13 needs bulk access in Isoline and a moved pin.
- Task 15 needs the checker and the catalogue of plan 1.1, Task 16 also its converted tests.
- Pull requests: Tasks 1 to 3; Tasks 4 to 8; Tasks 9 to 12; Task 13; Tasks 14 to 16.
