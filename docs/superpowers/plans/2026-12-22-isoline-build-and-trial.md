# Isoline in the Build, and the Trial: Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Build Isoline as part of Endo on every platform CI covers, then measure whether its garbage-collected objects are fast enough for Endo's values.

**Architecture:** Task 1 adds Isoline as a pinned CPM dependency with one small test, and is merged to master. Tasks 2 to 5 are the trial: one benchmark program with hand-written WebAssembly text, on a branch that is never merged. Task 6 writes down the results and decides whether the design stands.

**Tech Stack:** C++23, CMake with CPM, Catch2, Isoline (`isoline::core`, `isoline::text`), WebAssembly 3.0 text format.

**Spec:** `docs/superpowers/specs/2026-12-22-isoline-runtime-design.md`, steps 2 and 3.

## Global Constraints

- Isoline is pinned to commit `16bb7f7cf020a1ef69390a2f5303b68d36752a7f`, never to a branch name.
- Isoline links Endo's core-cpp (0.27.0) and libunicode (0.10.0). Needs endo#208 merged.
- Do not change `src/CoreVM/`, today's code generator, or how the shell runs programs. `endo` itself does not link Isoline yet.
- No workarounds for Isoline in Endo. A defect found here becomes an Isoline issue.
- **Short test cycles** (owner): build and run only the target a task touches. CI runs the rest.
- `AGENT.md` applies: `std::expected`, no C-style loops, Doxygen on public declarations, `CamelCase` constants, no `NOLINT`, `clang-format`.
- Commits end with `Signed-off-by: Christian Parpart <christian@parpart.family>`.
- On this Mac: `export PATH=/opt/homebrew/opt/llvm@23/bin:$PATH`, and configure with `-DENABLE_CLANG_TIDY=OFF`.

## Review Focus

1. **Offline or slow network at configure time:** Isoline is one more download. A second configure must not download again. Task 1.
2. **Static Linux build:** it has no other user of Isoline's signal and memory code. The test must run there, not only link. Task 1.
3. **A machine where the compiled engine cannot run:** the test must pass on the interpreter and say so. Task 1.
4. **Sanitizer builds:** AddressSanitizer needs all C++ code instrumented alike; mixed code gives false container-overflow reports. Task 1.
5. **Measurements that measure nothing:** the compiler or Isoline may remove work whose result is unused. Every benchmark checks its result. Tasks 2 to 5.

## Files

| Path | Responsibility |
|---|---|
| `cmake/EndoThirdParties.cmake` | Isoline's pin and options |
| `src/runtime/CMakeLists.txt`, `src/runtime/test_main.cpp`, `src/runtime/Isoline_test.cpp` | The first test, in the folder the runtime will live in |
| `trial/CMakeLists.txt`, `trial/Harness.hpp`, `trial/main.cpp` | Trial only: timing, engine setup, command line |
| `trial/{Strings,Values,Stopping,Sessions}.cpp` | Trial only: one group of measurements each |
| `docs/superpowers/specs/2026-12-22-isoline-trial-results.md` | Results and decision |

---

### Task 1: Isoline in the build

Branch `build/isoline` from master, its own pull request.

**Files:**
- Modify: `cmake/EndoThirdParties.cmake` (core-cpp's options; a new block after core-cpp), `src/CMakeLists.txt`, `.github/workflows/{build,clang-tidy,docs}.yml`, `packaging/deb/Dockerfile`, `AGENT.md` (component map and a short section next to core-cpp's)
- Create: `src/runtime/{CMakeLists.txt,test_main.cpp,Isoline_test.cpp}`

**Interfaces:**
- Produces: the targets `isoline::core` and `isoline::text` in every native build, and the test `test-endo-runtime`.

- [ ] **Step 1: Write the failing test** `Isoline_test.cpp`. It builds this module with `isoline::text::compileText(source, isoline::text::TextLimits {})`:

  ```wat
  (module
    (type $cell (struct (field i64) (field (ref null $cell))))
    (func (export "sum") (param $n i64) (result i64)
      (local $list (ref null $cell)) (local $total i64)
      (loop $build
        (local.set $list (struct.new $cell (local.get $n) (local.get $list)))
        (local.set $n (i64.sub (local.get $n) (i64.const 1)))
        (br_if $build (i64.gt_s (local.get $n) (i64.const 0))))
      (loop $add
        (local.set $total (i64.add (local.get $total) (struct.get $cell 0 (local.get $list))))
        (local.set $list (struct.get $cell 1 (local.get $list)))
        (br_if $add (i32.eqz (ref.is_null (local.get $list)))))
      (local.get $total)))
  ```

  | Test | Assertion |
  |---|---|
  | `Isoline.interpreter_runs_gc_objects` | `sum(100000) == 5000050000` with `ExecutionEngine::Interpreter` |
  | `Isoline.compiled_code_runs_gc_objects` | the same with `ExecutionEngine::Compiled` and the CPU's own features; where `api::bestExecutionEngine()` names a reason against it, `SKIP` with that reason |
  | `Isoline.a_trap_is_a_value` | a function with `unreachable` returns an error, and a second call to `sum` on the same store still works |

  100,000 cells exceed the 1 MiB trigger, so a collection happens.

  Set up engine and store as Isoline's `examples/hello/main.cpp` does, in one helper in the test file:
  `cpuFeatures` from `api::HostCpuFeatureProbe`, `engine.prepareThread()`, and
  `StoreOptions::stackFit = StackFit::FitToThisThread`. Without the last, the store is refused on Windows, whose main
  thread has a 1 MiB stack. `bestExecutionEngine()` does not check everything, so also `SKIP`, with the reason, if
  `load()` returns `EngineUnavailable` for the compiled engine.

- [ ] **Step 2: Add the dependency.** In the core-cpp block add `"CORE_CPP_WITH_TEXT ${_endo_core_cpp_native}"`: Isoline's configure needs `core::text` even though Endo links nothing that uses it. After core-cpp, natively and
  only `if(ENDO_TESTING)`, since nothing but the test uses Isoline yet:

  ```cmake
  CPMAddPackage(
      NAME isoline
      URL https://github.com/contour-terminal/isoline/archive/16bb7f7cf020a1ef69390a2f5303b68d36752a7f.tar.gz
      URL_HASH SHA256=fcc4bb1842d1cdfee8cfde949d822c2735faae157f1f82a9651d27d88c534f40
      EXCLUDE_FROM_ALL YES
      SYSTEM YES
      OPTIONS
          "ISOLINE_TESTING OFF"
          "ISOLINE_INSTALL OFF"
          "ISOLINE_C_API OFF"
          "ISOLINE_BUILD_EXAMPLES OFF"
          "ISOLINE_BUILD_IDENTITY_WITHOUT_CORE_CPP ON"
          "ISOLINE_SANITIZE ${_endo_isoline_sanitize}"
  )
  ```

  An archive, because CPM would otherwise clone the whole history for a commit. Keep the commit in a variable, used in
  the URL and the summary. `ISOLINE_BUILD_IDENTITY_WITHOUT_CORE_CPP` is needed because core-cpp fetched from its repository has no `MANIFEST`, which Isoline would hash into the identity of cached compiled code. Say so in the comment, and that Endo must not enable Isoline's code cache on disk while it is on. Add a row to the third-party summary.

- [ ] **Step 3: Sanitizers.** Set `_endo_isoline_sanitize` to `address` if `ENABLE_ASAN` is on, `thread` if `ENABLE_TSAN` is,
  and empty otherwise. Isoline must know about the sanitizer itself: it reserves more stack per call and builds
  different code for switching stacks. Do not call `enable_sanitizers()` on its targets.

- [ ] **Step 4: Add `src/runtime`** natively, before `shell`, following `src/http/CMakeLists.txt`: only `test-endo-runtime` for now, linking
  `isoline::text` (which brings `isoline::core`), `core::testing` and Catch2. Also call
  `enable_static_linking(test-endo-runtime)`, so that the static CI job tests a static program.

- [ ] **Step 5: Run only this test.**
  `cmake --preset clang-debug -DENABLE_CLANG_TIDY=OFF && cmake --build --preset clang-debug --target test-endo-runtime && ctest --preset clang-debug -R '^test-endo-runtime$'`
  Expected: PASS, no sanitizer report. Configure a second
  time: the log shows no download.

- [ ] **Step 6: Keep CI affordable.** Isoline is about 240 source files.
  - Raise `max-size` of the compiler caches in `build.yml` and `clang-tidy.yml` to `1G`, and give the static Linux and
    Windows jobs the same cache step as the others.
  - Pass `-DENDO_TESTING=OFF` in `packaging/deb/Dockerfile` and in the native configure of `docs.yml`. Neither runs
    tests, and the `.deb` build uses Clang 21, which Isoline does not support. It moves to 22 when `endo` links Isoline.
  - Record in the pull request: 257 s for a Release build from nothing and 5.3 MB for a stripped example (measured
    2026-12-22 on an Apple arm64 Mac with other work running), and how much longer each CI job takes than on master.

- [ ] **Step 7: Commit** `build: add Isoline, pinned to a commit`, open the pull request, wait for CI on all platforms. A failure inside Isoline is fixed there; the pin moves in a commit of its own.

### Task 2: Trial harness, and strings

Branch `trial/isoline-values`, from `build/isoline`. Tasks 2 to 5 stay on it. **Never merged.**

**Files:** Create `trial/{CMakeLists.txt,Harness.hpp,main.cpp,Strings.cpp}`; modify `CMakeLists.txt` (`add_subdirectory(trial)`).

**Interfaces:**
- Produces, in namespace `trial`:

  ```cpp
  struct Timing { double medianNs; double p90Ns; };                  // per item
  struct Result { std::string name; std::string engine; std::variant<Timing, uint64_t /*bytes*/, bool /*check*/> value; };
  /// Runs @p body 7 times, repeated until each run takes at least 20 ms. @p body returns a checksum;
  /// fails unless it equals @p expected.
  std::expected<Timing, std::string> repeated(uint64_t items, uint64_t expected, std::function<uint64_t()> const& body);
  /// Times each of @p count calls of @p body once, for work that cannot be repeated.
  std::expected<Timing, std::string> singles(std::size_t count, std::function<bool(std::size_t)> const& body);
  struct Guest;   // engine, store and instance of one text module, set up as in Task 1, built by:
  std::expected<std::unique_ptr<Guest>, std::string> load(std::string_view wat, isoline::api::ExecutionEngine engine,
                                                          isoline::api::Imports const& imports);
  void strings(std::vector<Result>&); void values(std::vector<Result>&);
  void stopping(std::vector<Result>&); void sessions(std::vector<Result>&);
  ```

  `trial [group…]` runs the groups named, all by default, for both engines, and prints a Markdown table, with
  the load average at start and end. Built in Release. The whole program takes at most one minute.

- [ ] **Step 1: Harness**, with one self-check: a wrong `expected` makes `trial` exit with 1.
- [ ] **Step 2: Measure strings** of 16 bytes, 1 KiB and 1 MiB, as `(array (mut i8))`, in nanoseconds per byte:

  | Name | What |
  |---|---|
  | `host-read-element` | host reads each byte with `Store::arrayGet()` |
  | `guest-copy-out` | guest loop copies the array into linear memory, host reads that memory |
  | `guest-copy-in` | host writes linear memory, guest loop fills a new array |
  | `concat` | guest joins two arrays with `array.copy` |
  | `host-create` | host makes an array with `defineArrayType()` and `newArray()`, then fills it with `arraySet()` |
  | `bulk-estimate` | one `Store::arrayLength()` call plus `memcpy`, per string: about what a bulk call in Isoline would cost |

- [ ] **Step 3: Run** `trial strings`, keep the table for Task 6, commit.

### Task 3: Values

**Files:** Create `trial/Values.cpp`.

- [ ] **Step 1: Measure** over 1,000,000 numbers, in nanoseconds per element. The list is built before the clock starts,
  except in the `map` rows, which build the result:

  | Name | What |
  |---|---|
  | `sum-unboxed` | list cells that hold an `i64` directly |
  | `sum-boxed` | generic cells holding a reference to a box `(struct (field i64))` |
  | `sum-i31` | generic cells holding `i31ref`, for small numbers |
  | `map-direct` | builds a new list, calling a known function |
  | `map-closure` | the same through a function object: compares the argument count, then `call_ref` with boxed argument and result |
  | `record-field` | reads one field of a record that starts with a descriptor |
  | `corevm-sum`, `corevm-map` | `[1..1000000] \|> fold 0 (fun a b -> a + b)` and `[1..1000000] \|> map (fun x -> x + 1) \|> length`, run by `endo -c` from the `endo-macos-arm64-dmg` artifact of master's latest CI run; the time of `[1..1000000] \|> length` is subtracted |
  | `partial-call` | a function object called with one argument too few, then with the rest |

- [ ] **Step 2: Measure collection:** time of one full collection with 100,000 live boxed cells, through `Store::collect()`.
- [ ] **Step 3: Run** `trial values`, keep the table, commit.

### Task 4: Stopping

**Files:** Create `trial/Stopping.cpp`.

- [ ] **Step 1: Check behaviour.** These are pass or fail, and `trial` exits with 1 if one fails:

  | Check | Expected |
  |---|---|
  | `failure` thrown inside nested cleanup | cleanup blocks run inside out, the entry reports `failure` with its mark number |
  | an error raised by cleanup during `failure` | the entry still reports `failure` |
  | flag set during an endless loop | loop ends, cleanup runs, the entry reports `cancelled` |
  | flag set twice more during cleanup | trap; the next call on the same store works |
  | `failure` thrown in one module, cleanup in another, both importing the tag | as in the first row |
  | tail calls through function objects, 10,000,000 deep, with a boxed result | returns; the stack does not grow |
  | `failure` crossing a host function that called back into the guest | cleanup on both sides of the host function runs |

- [ ] **Step 2: Measure** an empty counted loop of 100,000,000 iterations (10,000,000 on the interpreter), in nanoseconds per iteration: without a check, and with a counter in a global that calls a typed host function every 1,024 iterations.
- [ ] **Step 3: Run** `trial stopping`, keep the table, commit.

### Task 5: Prompt sessions

**Files:** Create `trial/Sessions.cpp`.

- [ ] **Step 1: Measure time to run** one prompt command, with one store that stays open: from an `isoline::binary::Module` in memory, which is what the code generator will produce, through `encodeModule()`, load, instantiate and first call. The module has one function, and imports a list built by one earlier module and a function from another. Report median and 90th percentile of 1,000 commands per engine, with `singles()`.
- [ ] **Step 2: Measure memory:** resident memory after 1,000 and after 10,000 such commands in one store, with `StoreLimits::maxInstances` raised to 100,000. Report bytes per command, from the difference of the two. Each module keeps a different constant, so that none can be shared. Run in a process of its own (`trial memory`).
- [ ] **Step 3: Measure start-up:** creating engine and store, and loading a module of 500 small functions, the size a library could have; for the compiled engine also with `loadPrecompiled()`, given a `cache::VerifiedObject` made from
  `precompile()` in the same process, as Isoline's `docs/cache.md` shows. `precompile()` itself is not timed.
- [ ] **Step 4: Run** `trial sessions`, keep the table, commit.

### Task 6: Results and decision

**Files:** Create `docs/superpowers/specs/2026-12-22-isoline-trial-results.md` on `feature/isoline-runtime`; modify the design where results change it.

- [ ] **Step 1: Write the results:** machine, commit, the four tables, and what each means for Endo. Say what was not measured (x86-64, Windows, real programs).
- [ ] **Step 2: Answer these questions**, each with its number:

  | Question | The design stands if |
  |---|---|
  | Are generic lists fast enough? | `sum-boxed` and `map-closure` in compiled code are no slower than CoreVM. The interpreter is reported, not judged |
  | Is the Ctrl-C check cheap? | it adds at most 1 ns per iteration in compiled code |
  | Is a prompt command quick? | the median is below 5 ms and the 90th percentile below 10 ms, of a budget of 20 ms; run with nothing else building |
  | Can a shell stay open? | 10,000 commands add less than 256 MB |
  | How should strings cross? | shows how much bulk access gains over `guest-copy-out`; decides the form of the change in Isoline |
  | Which engine at the prompt? | the one with the shorter median; the other stays for scripts |

- [ ] **Step 3: If a line fails,** propose a change to the design and bring it to the owner before anything is built on it. Update the calls the results settle: boxes or `i31ref`, engine, memory limit.
- [ ] **Step 4: Commit** `docs: record the Isoline trial`, tell the `endo-fv` session the outcome, and push `trial/isoline-values` only if the owner wants to keep it.
