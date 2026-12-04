# Per-command Environment Block Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** `& { NAME = expr; … } command` runs `command` with those variables added to the
environment of the external processes it spawns, without ever touching the shell's environment.

**Architecture:** The parser attaches a list of `EnvBinding`s to `ShellCommandExpr`. Codegen
evaluates the values once (converted to strings like `let export`) and, around every spawn the
command performs, emits `internal.env_overlay_add(SS)V` calls followed by the spawn and
`internal.env_overlay_clear()V`. The shell keeps that overlay only during that window and copies
it into every `SpawnConfig`; the platform layer merges it onto the inherited OS environment.
Because arguments (and their substitutions) are evaluated before the overlay is set, the extent is
lexical.

**Tech Stack:** C++23, CMake presets (`clangcl-debug` on this Windows machine, `clang-debug` on
POSIX), Catch2, endo-test `.endo` E2E tests.

**Spec:** `docs/superpowers/specs/2026-12-04-command-env-record-design.md`

## Global Constraints

- Follow `AGENT.md`: `std::expected` for fallible operations, no C-style loops (range-for /
  `std::views::iota`), Doxygen on new public declarations, `CamelCase` constants without `k`
  prefix, no `NOLINT`, warnings are errors, `clang-format` changed C++ files, `endo format`
  changed `.endo` files.
- No `#ifdef` platform checks in business logic; platform differences live in `src/platform/`.
- The shell's `_env` (`core::platform::ProcessEnvironment`) is never written by this feature,
  not even temporarily.
- No core-cpp changes.
- Values convert to strings exactly as `let export` does (`IRGenerator::convertToString`).
- Binding names must match `[A-Za-z_][A-Za-z0-9_]*`; anything else is a syntax error (designer's
  call, consistent with the spec's "names that are not endo identifiers" non-goal).
- Error text for in-process targets, verbatim:
  `environment block applies only to external programs; '<name>' runs inside the shell`
- Shell/builtin changes must build with `ENDO_ENABLE_AGENT` both `OFF` and `ON`.

## Review Focus

1. **Value containing `=`, spaces, quotes or non-ASCII** (`{ X = "a=b c ü" }`) — child must see
   it byte-exact (UTF-16 round trip on Windows). Test in Task 1 (merge) and Task 3 (E2E).
2. **Overriding an already-inherited variable** (`{ PATH = … }`, `{ HOME = … }`) — the child sees
   only the new value, one entry, never a duplicate; on Windows `{ Path = … }` replaces `PATH`.
   Test in Task 1.
3. **Command failure / program not found while the overlay is set** — the overlay must still be
   cleared, so the next plain command does not inherit it. Test in Task 3.
4. **Function using the block called twice / from a loop**, with values from parameters
   (`let f x = & { V = x } …`) — values are re-evaluated per call, free variables captured.
   Test in Task 3.
5. **Background job** (`& { A = "1" } cmd &`) — overlay applies to the job and is cleared before
   the prompt returns. Test in Task 3.

---

### Task 1: Platform — environment overlay in `SpawnConfig`

**Files:**
- Create: `src/platform/EnvironmentBlock.hpp`, `src/platform/EnvironmentBlock.cpp`,
  `src/platform/EnvironmentBlock_test.cpp`
- Modify: `src/platform/Process.hpp` (`SpawnConfig`), `src/platform/Process.cpp` (POSIX spawn,
  ~line 30-90), `src/platform/windows/WindowsProcess.cpp` (spawn, ~line 25-60),
  `src/platform/CMakeLists.txt` (sources + test)

**Interfaces:**
- Produces:
  - `using EnvironmentOverlay = std::vector<std::pair<std::string, std::string>>;` in
    `endo::platform` (`Process.hpp`).
  - `SpawnConfig::environmentOverlay` (`EnvironmentOverlay`, default empty = inherit unchanged,
    today's behaviour).
  - `enum class EnvNameCase { Sensitive, Insensitive };`
  - `[[nodiscard]] std::vector<std::string> mergeEnvironment(std::span<std::string const> base,
    EnvironmentOverlay const& overlay, EnvNameCase nameCase);` — `base` entries are `NAME=value`;
    result is `NAME=value` entries: base entries whose name is overridden are dropped, overlay
    entries appended in overlay order. Entries starting with `=` (Windows `=C:=C:\…`) are kept
    untouched. Sorted case-insensitively by name when `nameCase == Insensitive` (Windows block
    requirement); order otherwise preserved.

- [ ] **Step 1: Write failing Catch2 tests** in `EnvironmentBlock_test.cpp`:
  - `mergeEnvironment adds new variable` — base `{"A=1"}`, overlay `{{"B","2"}}` → contains
    `"A=1"`, `"B=2"`, size 2.
  - `mergeEnvironment overrides existing variable` — base `{"A=1","B=2"}`, overlay `{{"A","9"}}`,
    Sensitive → exactly one `A` entry, `"A=9"`.
  - `mergeEnvironment case-insensitive override` — base `{"PATH=x"}`, overlay `{{"Path","y"}}`,
    Insensitive → single entry `"Path=y"`; Sensitive → both entries kept.
  - `mergeEnvironment keeps drive entries` — base `{"=C:=C:\\x","A=1"}`, Insensitive →
    `"=C:=C:\\x"` present.
  - `mergeEnvironment value verbatim` — overlay `{{"X","a=b c \xC3\xBC"}}` → `"X=a=b c \xC3\xBC"`.
- [ ] **Step 2: Run** `cmake --build --preset clangcl-debug --target endo-platform-test` (or the
  existing platform test target name in `src/platform/CMakeLists.txt`) — expected: compile FAIL,
  `mergeEnvironment` undeclared.
- [ ] **Step 3: Implement** `EnvironmentBlock.{hpp,cpp}`, add `environmentOverlay` to
  `SpawnConfig`.
  - POSIX (`Process.cpp`): when the overlay is non-empty, build the merged `std::vector<std::string>`
    from `environ` and a `std::vector<char*>` envp **before `fork`**; in the child, assign
    `environ = envp.data();` right before `execvp` (no allocation after fork; `execvp` keeps its
    PATH search). Empty overlay → code path unchanged.
  - Windows (`WindowsProcess.cpp`): when non-empty, read `GetEnvironmentStringsW`, convert to UTF-8
    entries, `mergeEnvironment(…, EnvNameCase::Insensitive)`, convert back to one UTF-16 block
    (`entry\0…\0\0`) and pass as `lpEnvironment`. Empty overlay → `nullptr` as today.
  - Both platforms choose `EnvNameCase` inside their own implementation file — no `#ifdef` in
    shared code.
- [ ] **Step 4: Run** the platform test binary — expected: all `mergeEnvironment` tests PASS;
  full `ctest --preset clangcl-debug` still green.
- [ ] **Step 5: Commit** `feat(platform): add per-spawn environment overlay`

---

### Task 2: Test helper that prints environment variables

**Files:**
- Create: `src/endo-test/printenv/main.cpp`, `tests/shell/env_helper_smoke.endo`
- Modify: `src/endo-test/CMakeLists.txt`, `src/endo-test/TestExecutor.cpp` (seed, ~line 880)

**Interfaces:**
- Produces: executable target `endo-test-printenv`: for each argument `NAME`, prints one line —
  the variable's value, or `<unset>` if not set. Exit 0.
- Produces: shell-mode tests see `ENDO_TEST_PRINTENV` = absolute path of that executable in the
  seeded environment, so tests call `& "$ENDO_TEST_PRINTENV" NAME`.

- [ ] **Step 1: Write the smoke test** `tests/shell/env_helper_smoke.endo` (`# mode: shell`):
  `let v = & "$ENDO_TEST_PRINTENV" ENDO_SURELY_UNSET_VAR` then `println v`; expect `<unset>`.
- [ ] **Step 2: Run** `build/clangcl-debug/.../endo-test --dir tests/shell` (path per build tree) —
  expected FAIL (variable empty / program not found).
- [ ] **Step 3: Implement** the helper (plain `std::getenv`, no endo dependencies; add the
  Windows-dialog suppression link that every executable gets), add a compile definition
  `ENDO_TEST_PRINTENV_PATH="$<TARGET_FILE:endo-test-printenv>"` to `endo-test`, make `endo-test`
  depend on it, and seed `ENDO_TEST_PRINTENV` in `TestExecutor.cpp` next to `PATH`/`HOME`.
  Shell-mode tests use an in-memory file system, so `resolveProgram` (`CommandBuilder.cpp:491`)
  will not find the real file: register it in the mock FS as an executable file at its absolute
  path (via the test FS's add-file API, marked executable) so resolution succeeds and the real
  spawn runs the real binary.
- [ ] **Step 4: Run** the smoke test — expected PASS; `ctest --preset clangcl-debug` green.
- [ ] **Step 5: Commit** `test: add endo-test-printenv helper for environment tests`

---

### Task 3: Syntax, codegen and runtime for `& { … } command`

**Files:**
- Modify: `src/endo-language/ast/AST.hpp` (`ShellCommandExpr`, ~line 1536),
  `src/endo-language/parser/Parser.cpp` (`parseShellCommandExpr`, line 5272),
  `src/endo-language/types/TypeInferencer.cpp`, `src/endo-language/sema/FreeVariableCollector.cpp`,
  `src/endo-language/ide/DiagnosticsCollector.cpp`, `src/endo-language/ast/ASTPrinter.cpp`,
  `src/endo-language/codegen/IRGenerator.{hpp,cpp}` (`visit(ShellCommandExpr)` 9452,
  `visit(ProgramCall)` 2522, `visit(CallPipeline)` 1708),
  `src/endo-language/builtins/` (compile-only signatures of the two new internal builtins, next to
  the existing `internal.redirect_start` declaration),
  `src/shell/Shell.hpp`, `src/shell/builtins/Registration.cpp` (next to `internal.redirect_*`,
  ~line 191), every `SpawnConfig` construction in `src/shell/` (`ProcessExecution.cpp:187, 280`,
  `CommandBuilder.cpp:89, 164`, `JobControl.cpp:454, 544`, `InlineCommands.cpp:2823` (timeout),
  `Environment.cpp:441`, `Registration.cpp:691, 814, 868`),
  `src/shell/builtins/CommandBuilder.cpp` (`resolveProgram`, line 491)
- Test: `tests/shell/env_block_*.endo`, parser cases in `src/endo-language/parser/Parser_test.cpp`
  (or the existing parser test file)

**Interfaces:**
- Consumes: `SpawnConfig::environmentOverlay`, `EnvironmentOverlay` (Task 1);
  `ENDO_TEST_PRINTENV` (Task 2).
- Produces:
  - `struct EnvBinding { std::string name; std::unique_ptr<Expr> value; SourceLocation location; };`
    and `std::vector<EnvBinding> ShellCommandExpr::environment;`
  - Runtime builtins `internal.env_overlay_add(SS)V` (append name/value to the shell's overlay)
    and `internal.env_overlay_clear()V`.
  - `void Shell::applyChildEnvironment(SpawnConfig& config) const;` — copies the current overlay
    into `config.environmentOverlay`; called at **every** `SpawnConfig` site listed above (the
    overlay is non-empty only inside the add…clear window, so this is safe everywhere).
  - `[[nodiscard]] EnvironmentOverlay const& Shell::childEnvironmentOverlay() const noexcept;`
    (Task 4 uses it).

- [ ] **Step 1: Write failing E2E tests** (`# mode: shell`, all capture via `let v = & …` then
  `println v`):
  - `env_block_basic.endo`: `& { JAMES = "James Webb" } "$ENDO_TEST_PRINTENV" JAMES` → `James Webb`;
    then `println ((env "JAMES") |> Option.defaultValue "<none>")` → `<none>`.
  - `env_block_override.endo`: `let export FOO = "outer"`; block `{ FOO = "inner" }` → child prints
    `inner`; shell `env "FOO"` still `outer`.
  - `env_block_values.endo`: `{ N = 42; B = true; S = $"x{1+1}"; V = someVar }` → `42`, `true`,
    `x2`, value of `someVar`; plus `{ X = "a=b c ü" }` → `a=b c ü` (Review Focus 1).
  - `env_block_multi.endo`: two bindings, newline-separated and `;`-separated forms, both visible.
  - `env_block_pipeline.endo`: `& { A = "1" } "$ENDO_TEST_PRINTENV" A | "$ENDO_TEST_PRINTENV" A`
    — last stage output `1`; and `… "$ENDO_TEST_PRINTENV" A | head -1` → `1` (mixed pipeline
    accepted).
  - `env_block_lexical.endo`: `& { A = "1" } "$ENDO_TEST_PRINTENV" A $(& "$ENDO_TEST_PRINTENV" A)`
    → first line `1`, second `<unset>`.
  - `env_block_cleared.endo`: a block command whose program does not exist, then a plain
    `& "$ENDO_TEST_PRINTENV" A` → `<unset>` (Review Focus 3).
  - `env_block_function.endo`: `let claude-james ...args = & { JAMES = "James Webb" } "$ENDO_TEST_PRINTENV" ...args`
    then `let v = claude-james JAMES` → `James Webb`; and `let f x = & { V = x } "$ENDO_TEST_PRINTENV" V`
    called with `"a"` then `"b"` → `a`, `b` (Review Focus 4).
  - `env_block_path.endo`: `{ PATH = "<dir of helper>" }` with bare program name resolves via the
    overridden PATH (name the helper by its file name; dir from `ENDO_TEST_PRINTENV`).
  - `env_block_timeout.endo`: `& { A = "1" } timeout 5 "$ENDO_TEST_PRINTENV" A` → `1`.
  - `env_block_background.endo`: background job sees the variable (redirect its output to a file
    in the test dir, `wait`, read the file), then a plain command sees `<unset>` (Review Focus 5).
  - Parser tests: `& { } x` → syntax error; `& { A = "1"; A = "2" } x` → error mentioning the
    duplicate name `A`; `& { my-var = "1" } x` → syntax error (invalid name).
- [ ] **Step 2: Run** `endo-test --dir tests/shell` and the parser test binary — expected FAIL
  (`{` after `&` is a parse error today).
- [ ] **Step 3: Implement.**
  - Parser: in `parseShellCommandExpr`, after consuming `&` and **before** `leaveFSharpExpr()`, if
    the current token is `Token::BraceOpen`, parse `IDENT '=' fsharp_expr` separated by `;` or
    line feeds until `}`; empty block / duplicate / invalid-name errors as above.
  - TypeInferencer infers each value; FreeVariableCollector visits each value (closures);
    DiagnosticsCollector and ASTPrinter visit/print the bindings.
  - IRGenerator: in `visit(ShellCommandExpr)` evaluate each value once via `convertToString` into a
    member `std::vector<std::pair<std::string, CoreVM::Value*>> _envOverlay` (save/restore the
    previous member around the command — nested `&` inside arguments must not inherit it). In
    `visit(ProgramCall)` and each stage of `visit(CallPipeline)`, take the overlay with
    `std::exchange(_envOverlay, {})` at entry (so substitutions inside arguments see none),
    and after redirects and argument building, immediately before the spawning call
    (`callProcess` / `execBuiltCommand*`), emit one `internal.env_overlay_add` per binding; right
    after the spawning call emit `internal.env_overlay_clear`; restore the member at exit.
  - Shell: overlay member, the two builtins, `applyChildEnvironment` at every listed site;
    `resolveProgram` uses the overlay's `PATH` (name match per platform rules — reuse
    `CommandResolver` with an environment view whose `PATH` is overridden) when the overlay
    binds `PATH`.
  - Make the clear unconditional on every exit from the spawning builtins as well (failures,
    not-found) so the overlay never outlives its command (Review Focus 3): clear in the builtins'
    early-return paths or via a scope guard in `internal.env_overlay_clear` pairing.
- [ ] **Step 4: Run** `endo-test --dir tests` and `ctest --preset clangcl-debug` — expected all
  PASS.
- [ ] **Step 5: Commit** `feat(language): per-command environment block for & commands`

---

### Task 4: Reject blocks that cannot reach any external program

**Files:**
- Modify: `src/endo-language/codegen/IRGenerator.cpp` (`visit(ShellCommandExpr)`),
  `src/endo-language/parser/Parser.cpp` (directive builtins after `& { … }`),
  `src/shell/builtins/ProcessExecution.cpp` (`builtinCallProcess`, `.endo` branch ~line 175)
- Test: `tests/errors/env_block_builtin.endo`, `tests/errors/env_block_directive.endo`,
  `tests/errors/env_block_script.endo`, `tests/shell/env_block_mixed_ok.endo`

**Interfaces:**
- Consumes: `ShellCommandExpr::environment` (Task 3), `Shell::childEnvironmentOverlay()` (Task 3),
  `endo::userFacingBuiltins()` (`BuiltinSignatures.hpp:68`, includes registered inline builtins).

- [ ] **Step 1: Write failing tests:**
  - `env_block_builtin.endo`: `& { A = "1" } rm foo` → `# expect-error:` the verbatim message with
    `'rm'`.
  - `env_block_directive.endo`: `& { A = "1" } cd /` → same message with `'cd'`.
  - `env_block_script.endo` (shell mode, aux file `tool.endo`): `& { A = "1" } ./tool.endo` →
    runtime error output containing the message with `'./tool.endo'`, exit 1, script not run.
  - `env_block_mixed_ok.endo`: `& { A = "1" } "$ENDO_TEST_PRINTENV" A | head -1` and
    `& { A = "1" } rm -f nothing && "$ENDO_TEST_PRINTENV" A` → both accepted, print `1`.
- [ ] **Step 2: Run** the four tests — expected FAIL.
- [ ] **Step 3: Implement.** Compile time: collect every program name of the command's
  `ProgramCall`s (literal names only); if every one is a directive builtin or a name in
  `userFacingBuiltins()` that is not a property, report the error at the `&` location naming the
  first program. Any non-literal (runtime) program name → no compile-time error. Runtime: in
  `builtinCallProcess`, when the overlay is non-empty and the call is not a pipeline stage and the
  resolved program is a `.endo` script, print the error, exit 1, do not run it.
- [ ] **Step 4: Run** `endo-test --dir tests` — expected all PASS.
- [ ] **Step 5: Commit** `feat(language): reject environment blocks on in-process-only commands`

---

### Task 5: Formatter and highlighting

**Files:**
- Modify: `src/endo-language/format/SourceFormatter.cpp` (`visit(ShellCommandExpr)` ~2266, and
  the location visitors ~255-300 / 470-480 if they walk `ShellCommandExpr`),
  `src/endo-language/lexer/ContextAwareTokenizer.cpp` (~94-150)
- Test: formatter Catch2 test file next to `SourceFormatter.cpp` (existing `*_test.cpp`),
  tokenizer test next to `ContextAwareTokenizer.cpp`

- [ ] **Step 1: Write failing tests:** formatting `&{JAMES="James Webb";X=1}  claude  --resume`
  yields `& { JAMES = "James Webb"; X = 1 } claude --resume`; a block exceeding the line limit
  formats one binding per line in record-literal style; formatting is idempotent. Tokenizer:
  in `& { JAMES = "x" } claude`, `JAMES` is classified as a variable/property, `"x"` as a string,
  `claude` as the command word (same category a plain `& claude` gets today).
- [ ] **Step 2: Run** — expected FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** the tests, then `endo format --check --recursive tests` (the
  `check-endo-formatting` ctest) — expected PASS.
- [ ] **Step 5: Commit** `feat(format): format and highlight environment blocks`

---

### Task 6: Documentation and roadmap

**Files:**
- Modify: `docs/language/command-execution.md` (new subsection after "Quoting the Program Path"),
  `docs/language/grammar.md` (lines ~197-228: `shell_command_expr`, `env_block`, `env_binding`
  productions from the spec; also add `=` to `bare_word`, which the lexer already allows),
  `ROADMAP-Language.md`

- [ ] **Step 1: Write** the subsection: syntax, scope (all external processes of that `&`,
  lexical — not `$(…)` in arguments), mixed pipelines, `PATH` lookup, Windows case-insensitive
  names, the in-process error, non-goals (no unset, no `exec`), and the `claude-james` example.
  Mark the example blocks so the docs checker runs them only if they are runnable (use
  `<!-- endo-no-check -->` where they call external programs).
- [ ] **Step 2: Run** `ctest --preset clangcl-debug` (docs example checks, if any) — expected PASS.
- [ ] **Step 3: Commit** `docs: document per-command environment blocks`

---

### Task 7: User config (main session, after Tasks 1-6 are merged into the build in use)

**Files:**
- Modify: `C:/Users/c.parpart/AppData/Roaming/endo/init.endo` (outside the repo; not committed)

- [ ] **Step 1: Append** after the existing `PATH` block:
  ```endo
  let claude-james ...args = & { JAMES = "James Webb" } claude ...args
  ```
- [ ] **Step 2: Verify** with the freshly built `endo`: start it non-interactively (e.g.
  `endo -c "exit 0"` or the equivalent flag) → no init errors; then
  `endo -c "let v = & { JAMES = \"James Webb\" } cmd /c echo %JAMES%; println v"` → `James Webb`,
  and `endo -c "println ((env \"JAMES\") |> Option.defaultValue \"<none>\")"` → `<none>`.
- [ ] **Step 3: Report** to the user that `claude-james` is in place (no commit — user file).
