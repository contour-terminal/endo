# Endo — Agent Guidelines

## Project Architecture

Endo is a modern interactive shell combining F#-style functional programming with bash-style shell scripting.

### Compilation Pipeline

```
Source → Lexer → Parser → AST → Semantic Analysis → Code Generation → CoreVM (bytecode execution)
```

### Component Map

| Directory | Purpose |
|-----------|---------|
| `src/CoreVM/` | Bytecode virtual machine, IR, type system, garbage collector, runtime |
| `src/endo-language/` | Compiler frontend: lexer, parser, AST, semantic analysis, codegen, formatter, IDE support |
| `src/shell/` | Interactive shell: builtins, job control, completion, history, TTY abstraction |
| `src/frontend/` | Front end of the strict language, behind `endo check`: parser, names, types, rules, and the translation into the typed tree. Free of CoreVM |
| `src/typedtree/` | The typed tree, what the front end hands on: its data, text form and validator. Described in `docs/internals/typed-tree.md` |
| `src/lsp/` | Language Server Protocol implementation (50+ providers across 4 tiers) |
| `src/platform/` | endo's own OS abstraction: processes (`ProcessManager`), `Pipe`, `ProcessProvider`, `ProjectFileTree`, install paths. The generic layer is core-cpp's `core::platform` |
| `src/agent/` | AI agent integration (LLM providers, MCP client) |
| `src/dap/` | Debug Adapter Protocol |
| `src/editor-protocol/` | Editor communication abstractions (`DocumentStore`, JSON transport) |
| `src/http/` | HTTP client abstraction (for `fetch` builtin) |
| `src/commands/` | The built-in commands that need no shell (`cat`, `sort`, …): what they may use (`Context`), their table, and how they read and write. Today's shell runs them too. Uses neither the language nor the shell |
| `src/runtime/` | Endo's future runtime on Isoline: the runtime module, and sessions, which link compiled modules and run them. In `endo` only with `ENDO_ISOLINE_SHELL` |
| `src/runtime/library/` | The library of the strict language: `Natives.endoi` declares the built-in types and the functions that the runtime implements, `Prelude.endo` and `Seq.endo` are written in Endo |
| `src/codegen/` | Endo's future code generator, from checked files to WebAssembly modules for `src/runtime`; so far the builders for modules and functions |
| `src/endo-test/` | E2E test runner for `.endo` test files |
| `src/testing/` | The Windows dialog suppression linked into every executable (`cmake/WindowsDialogs.cmake`) |
| `tests/` | E2E test files organized by category (37+ subdirectories) |
| `tests-strict/` | Programs in the strict language, checked by the tests of `src/frontend/`; those in `docs/` are the samples of `docs/strict/language/` |
| `docs/language/` | Language specification (18 pages, MkDocs site) |
| `docs/strict/` | Pages in the strict language, which replace today's at the switch; not published before |

---

## Design Patterns & Principles

**Dependency injection and data-driven design are always prioritized.** Treat both as the default for new code, not as optional refinements. Deviate only when there is a strong, explicitly-stated reason (e.g. a measured hot path where indirection is unacceptable), and call out that justification in the code and the PR summary.

### Dependency Injection via Constructor Injection

All OS, file system, network, and I/O access is abstracted behind interfaces and injected via constructors. Never hard-code side effects.

Canonical examples:
- `src/shell/TTY.hpp` — abstract terminal interface with `PosixTTY` / `WindowsTTY` implementations
- `core::platform::FileSystem` (`<core/platform/FileSystem.hpp>`, core-cpp) — file system abstraction (exists, read, write, list, metadata)
- `src/platform/ProcessProvider.hpp` — process listing abstraction (Linux, Darwin, Windows)
- `core::platform::ProcessEnvironment` (`<core/platform/ProcessEnvironment.hpp>`, core-cpp) — the environment a shell reads, sets and exports (POSIX, Windows); a read-only consumer takes `core::Environment const&`
- `core::platform::WorkingDirectory` (`<core/platform/WorkingDirectory.hpp>`, core-cpp) — the working directory `cd` changes, injected beside the environment
- `src/http/HttpClient.hpp` — HTTP abstraction injected into `ProviderFactory`, `McpClient`

When adding new functionality that touches the OS or network, define an abstract interface in `src/platform/` (or the relevant component), implement per-platform, and inject it.

### Data-Driven Design

Drive behavior from data — tables, descriptors, configuration — rather than from hand-written per-case logic. The goal is to avoid naive, repetitive implementations: when you find yourself writing N near-identical branches, copy-pasted blocks that differ only in a few constants, or several `switch`/`if` ladders that must be kept in lockstep, replace them with a single set of data and one piece of code that interprets it. Adding a new case should mean adding a data row, not writing new logic.

Reach for this pattern when you see:
- Repeated `switch`/`if` ladders over a closed set of cases
- Copy-pasted code blocks differing only in literal values (names, flags, descriptions, types)
- Several features (dispatch, parsing, help text, completion, LSP) that must all be updated together whenever a case is added — a sign they should share one descriptor

Canonical example: builtin metadata is declared once in `static constexpr` descriptor tables and consumed by many features. The `InlineOptionDef[]` tables in `src/commands/Table.cpp` (e.g. `RmOptions`, `CpOptions`) declare each builtin's flags a single time, and that one declaration drives dispatch, argument parsing, help generation, completion, and LSP. To teach a builtin a new flag you add a row to its table — no new branching code. See "Adding a New Builtin Function" below for the practical workflow.

- Avoid hardcoding values; use configuration, tables, or descriptors
- Prefer a descriptor table feeding many consumers over parallel hand-maintained code paths
- As stated above, prioritize this approach by default; deviate only with a strong, documented reason

### Error Handling: `std::expected<T, E>`

Use `std::expected` for all fallible operations. Prefer monadic chaining (`and_then`, `or_else`, `transform`, `transform_error`) over if/else chains. Do not use `crispy::result` — `std::expected` is the standard.

Example:
```cpp
return sendRequest("initialize", std::move(params))
    .and_then([this](nlohmann::json const& result) -> std::expected<Capabilities, Error> {
        // ...
    });
```

Exceptions are reserved for truly exceptional, unrecoverable situations (e.g., `QuotaExceeded` in the VM).

### AST Visitor Pattern

Compiler and LSP features that traverse the AST use `ast::Visitor` and `pattern::PatternVisitor`. Follow this pattern for new language features (see `src/endo-language/format/SourceFormatter.cpp` as a canonical example).

### Memory Management

- Smart pointers (`std::unique_ptr`, `std::shared_ptr`) for ownership
- RAII for resource management
- Mark-and-sweep garbage collection exists **only inside CoreVM** for cyclic references among `TypedObject` instances — do not use or extend it elsewhere

---

## C++ Coding Guidelines

- Prefer C++23: `constexpr`, `std::ranges`, `std::format`, `std::expected`, structured bindings
- C-style loops are forbidden; use range-based for loops exclusively
- Use `std::views::iota` and other views for generating and transforming ranges
- Use `std::span` for passing arrays and contiguous sequences
- Use `auto` type deduction to improve readability
- Use `const` correctness throughout (refs, pointers, member functions)
- Mark return values `[[nodiscard]]` where ignoring the result would be a bug
- Document new public functions, classes, structs, and their members using Doxygen style:
  ```cpp
  /// Short description.
  /// @param name Description.
  /// @return Description.
  ```
- Naming conventions and static analysis rules are defined in `.clang-tidy` (authoritative source); clang-tidy runs automatically in debug builds
- Constants — including `static constexpr` descriptor tables and class constants — are `CamelCase` with **no prefix** (`WhichOptions`, `RmOptions`, `DefaultPathExt`). Never use the Google-style `k` prefix (`kWhichOptions`)
- Code formatting rules are defined in `.clang-format`; run `clang-format` after changes
- Do not suppress clang-tidy warnings with `NOLINT` comments; fix the underlying issue
- Use smart pointers for ownership; do not use raw owning pointers
- Do not introduce new third-party dependencies without strong justification
- Do not bypass the platform abstraction layer in `src/platform/`

---

## Endo Language & Documentation

- The language specification lives in `docs/language/` (multiple pages covering types, functions, pattern matching, error handling, etc.)
- Implementation status is tracked in `ROADMAP-Language.md`
- Be humble and factual in documentation. Avoid marketing language. Be transparent about limitations and current state.

---

## core-cpp

The generic code endo shares with the other Contour Terminal projects comes from
[core-cpp](https://github.com/contour-terminal/core-cpp), pinned by tag in
`cmake/EndoThirdParties.cmake` (`CPMAddPackage(NAME core-cpp ... GIT_TAG <tag or commit>)`):

| Module | Namespace, headers | Replaces |
|---|---|---|
| `core::base`, `core::log`, `core::cli` | `core::`, `<core/...>` | contour's `src/crispy` (generic half) |
| `core::platform` | `core::platform::`, `<core/platform/...>` | the generic half of `src/platform` |
| `core::async` | `core::async::`, `<core/async/...>` | contour's `src/coro` |
| `core::net` | `core::net::`, `<core/net/...>` | contour's `src/net` (`httpServe`) |
| `core::tui` | `core::tui::`, `<core/tui/...>` | `src/tui` |
| `core::testing` | `core::testing::`, `<core/testing/...>` | the `src/testing` helpers |

Under Emscripten only core-cpp's WebAssembly subset is built: `core::base`, `core::log`,
`core::cli` and the subset of `core::platform` that the compiler's `ModuleLoader` needs.

**Never work around core-cpp from here.** A defect or a missing seam is fixed in core-cpp,
released, and picked up by moving the pin. To build against a local core-cpp checkout:

```bash
cmake --preset clang-debug -DCPM_core-cpp_SOURCE=/path/to/core-cpp -DUSE_COMPILER_CACHE=OFF
```

`USE_COMPILER_CACHE=OFF` because fastcache-cc can replay a stale object after a header under
that path changes
([fastcached#1597](https://github.com/LASTRADA-Software/fastcached/issues/1597)).

endo's own language highlighting is not core-cpp's: `Shell` owns a
`core::tui::SyntaxHighlighterRegistry`, registers the endo language in it (`.endo` files,
```` ```endo ```` fences), and hands it to every renderer that highlights.

---

## Isoline

[Isoline](https://github.com/contour-terminal/isoline), the WebAssembly runtime of the Contour Terminal
projects, will replace CoreVM together with the switch to the strict language. For now only tests use it, and
`endo` itself if it is configured with `-DENDO_ISOLINE_SHELL=ON` (default `OFF`); a build with neither does not
fetch it.

- With the option, `endo --engine=isoline FILE.tree` runs a typed tree in its text form. In `src/shell` only
  `engine/Engine.cpp` may use `src/codegen` and `src/runtime`, and no header there names an `isoline::` type.
- What it costs is in `docs/internals/runtime.md`.
- It is pinned to a commit in `cmake/EndoThirdParties.cmake`; it has no release yet. To move the pin, change the
  commit and the archive's SHA-256 together, in a commit of its own.
- **Never work around Isoline from here**, as with core-cpp.
- It uses Endo's core-cpp and libunicode. Neither may be older than what Isoline's `vendor/core-cpp` needs.
- It needs Clang 19 or newer, or GCC 14 or newer. `-DENDO_TESTING=OFF` builds endo without it,
  unless `ENDO_ISOLINE_SHELL` is on.
- To build against a local checkout: `-DCPM_isoline_SOURCE=/path/to/isoline -DUSE_COMPILER_CACHE=OFF`.

---

## Building

The AI agent features (`src/agent/`, agent mode in the shell, MCP) are experimental and
opt-in: `ENDO_ENABLE_AGENT` defaults to `OFF`. Use the `clang-debug-agent` preset (or pass
`-DENDO_ENABLE_AGENT=ON`) when working on them. With the option off, `src/agent` is not
built at all, `AgentModeSession.cpp` is dropped from `endo-shell`, the llama.cpp dependency
is skipped, and `Shell::registerAgentConfigBuiltins()` registers no-op stubs driven by
`agentPropertyDescriptors()` so `init.endo` scripts still load. CI covers both
configurations; changes to shell builtins or `Shell.cpp` should be checked in both.

Every target under `src/` compiles with the pedantic warning set in `cmake/PedanticCompiler.cmake`,
and warnings are errors (`ENDO_WARNINGS_AS_ERRORS`, default `ON`; pass `OFF` to see every warning at
once instead of stopping at the first). New targets get this automatically. Fix a warning in source —
the handful the module switches off are listed there, each with its reason.

```bash
# Configure (debug with ASAN, UBSAN, clang-tidy)
cmake --preset clang-debug

# Same, with the experimental AI agent features compiled in
cmake --preset clang-debug-agent

# Build
cmake --build --preset clang-debug

# Run all tests
ctest --preset clang-debug

# Coverage
cmake --preset clang-coverage
cmake --build --preset clang-coverage --target coverage
# HTML report in build/clang-coverage/coverage/

# Release (for performance testing)
cmake --preset clang-release
cmake --build --preset clang-release
```

### Compiler caching

`USE_COMPILER_CACHE` (default ON, `cmake/CompileCache.cmake`) fronts the compiler with a caching
launcher. It picks the first of these that is installed and usable:

1. `fastcache-cc` — picked whenever a cache actually answers. The address defaults to fastcached's
   own port, `127.0.0.1:6674`, so an installed daemon needs no configuration; that is also where a
   `fastcache-compile-node`'s `--listen-node` sits, so a single-node cluster is picked up the same
   way a stock `fastcached` is. `FASTCACHE_ADDR=host:port` in the environment points it at any
   other daemon, local or remote, and takes effect on the next configure of an existing build tree
   too, rather than being frozen at what the first one saw; `-DFASTCACHE_ADDR=host:port` overrides
   even that for the run it is passed on, and an empty value opts out. Configure
   verifies the cache end to end by compiling one tiny file through the launcher — ~0.1 s when a
   daemon answers, capped at 10 s when none does — and falls through to the next launcher when
   nothing answers, naming the address it tried. `fastcache-cc` never fails a build, it just stops
   caching, so being told is the point. Its cache entries are portable across checkout paths, so
   CI and local builds share hits.
2. `sccache` — **never selected automatically**; it needs `-DALLOW_SCCACHE_FALLBACK=ON`. Silently
   standing in for a `fastcache-cc` that could not reach its daemon is how a project stops noticing
   that its own cache is unused. Opted into, it keeps this rank, ahead of `ccache`.
3. `ccache`

`-DUSE_COMPILER_CACHE=OFF` disables all of them. A launcher supplied externally
(`-DCMAKE_CXX_COMPILER_LAUNCHER=...`, a preset, or a toolchain file) is always left untouched.
Precompiled headers and C++20 module scanning are switched off whenever a launcher is active —
neither survives a cache hit, and this project uses neither. While a launcher is active the module
also adds `-fdebug-prefix-map` rules so a replayed object's debug info names no particular checkout.

A daemon that answers but refuses the launcher's **wire version** is reported as a `CMake Warning`
rather than a status line: that is the one rejection reason meaning a cache exists, is running, and
is not being used. It is never fatal — a launcher out of step with its daemon is normal during a
rollout, and this module may not fail a configure.

`cmake/CompileCache.cmake` is a verbatim vendored copy of `cmake/portable/CompileCache.cmake` from
[LASTRADA-Software/fastcached](https://github.com/LASTRADA-Software/fastcached). Fixes belong
upstream; refresh it by copying the file over rather than editing it here. It carries options this
project does not set — `FASTCACHE_AUTO_INSTALL` fetches the launcher when none is installed, and
`FASTCACHE_AUTO_START` starts a daemon when none answers, both `OFF` by default.

---

## Testing

### Prefer endo-test (E2E tests)

Write E2E tests as `.endo` files in the `tests/` directory. Organize by category (e.g., `tests/builtins/`, `tests/control-flow/`, `tests/patterns/`).

**Test file format** — directives at top, source code below:

```endo
# description: What this test verifies
# expect: expected output line (repeatable, joined with \n)
# expect-exit: 0
# mode: execute

let x = 42
println x
```

**Key directives:**

| Directive | Purpose |
|-----------|---------|
| `# description: <text>` | Human-readable test description |
| `# expect: <line>` | Expected output line (repeatable) |
| `# expect-exit: <code>` | Expected exit code (default: 0) |
| `# expect-error: <substring>` | Expected compilation error (repeatable) |
| `# expect-nonempty` | Assert output is non-empty |
| `# mode: <mode>` | `execute` (default), `ir-only`, `parse-only`, `structured`, `shell` |
| `# skip: <reason>` | Skip this test |
| `# mock-env: KEY=VALUE` | Set mock environment variable |
| `# mock-which: PROG=/path` | Set mock which path |
| `# expect-env: KEY=VALUE` | Verify environment variable after execution |
| `# aux-file: <filename>` | Start auxiliary file section (multi-file/module tests) |
| `# main-file:` | End aux file section |
| `# module-path: <path>` | Add module search path |
| `# session-separator: <sep>` | Split source into REPL prompts |
| `# source-file: <path>` | Load external file as session prompt |
| `# unused-detection` | Enable unused value detection |
| `# mock-clipboard: <terminal>` | Terminal `clip` talks to in shell mode: `osc52` (default), `osc5522`, `deny`, `silent`, `none` |
| `# expect-clipboard: <line>` | Expected clipboard content line (repeatable, joined with \n; `\n` and `\\` are escapes) |
| `# expect-clipboard-type: <mime>` | Expected MIME type of the last copy (empty for OSC 52) |
| `# expect-clipboard-target: <sel>` | Expected selection of the last copy: `clipboard` or `primary` |

**Test modes:**
- `execute` — full pipeline: parse, analyze, codegen, run (default)
- `ir-only` — parse and generate IR only, no execution
- `parse-only` — parse only, verify no parse errors
- `structured` — execute with pre-populated structured command state
- `shell` — execute through a real Shell instance (for script/module tests)

### Use Catch2 only when endo-test cannot cover it

Catch2 unit tests go in the source tree as `*_test.cpp` files. Use them for:
- Internal data structures (PrefixTree, Cidr, ObjectPool)
- Parsing logic that needs programmatic assertions (InlineArgParser, FindExpression)
- Components that don't produce observable output (GarbageCollector, TypeSystem)

If the behavior can be expressed as "given this source, expect this output/error", use endo-test instead.

### Formatting `.endo` files

Configuration is in `.endo-format`. When `.endo` files are created or updated, format them:
```bash
endo format <file.endo>       # format in place
endo format --check <file>    # verify formatting (used in CI)
```

---

## Adding Features

### New Builtin Function

1. **Register** the builtin in `src/shell/builtins/Registration.cpp` using the method-chaining API:
   ```cpp
   _runtime.registerFunction("name")
       .param<CoreVM::CoreNumber>("arg")
       .returnType(CoreVM::LiteralType::Void)
       .bind(&Shell::builtinName, this);
   ```
2. For inline builtins (commands with options/flags), add a row in `src/commands/Table.cpp` and a function that takes a `commands::Context`, or, if the command needs the shell itself, an entry in `src/shell/builtins/InlineCommandDescriptors.cpp` — this drives dispatch, arg parsing, help text, and completion
3. **Document** in `docs/language/standard-library.md` and ensure the builtin metadata provides description text for LSP hover/completion
4. **Register for LSP** via `src/endo-language/builtins/BuiltinSignatures.hpp` (`registerInlineBuiltins()`)
5. **Test** with endo-test E2E tests in `tests/builtins/`

### New Language Syntax / Semantics

1. **Specify** in the relevant `docs/language/` page
2. **Lexer** — add tokens in `src/endo-language/lexer/`
3. **Parser** — add AST nodes and parsing in `src/endo-language/parser/`
4. **Semantic analysis** — add type checking in `src/endo-language/sema/`
5. **Code generation** — emit bytecode in `src/endo-language/codegen/`
6. **Formatter** — handle the new AST nodes in `src/endo-language/format/SourceFormatter.cpp`
7. **LSP providers** — update relevant providers (completion, hover, semantic tokens, etc.) in `src/lsp/`
8. **Test** with endo-test E2E tests covering happy path, errors, and edge cases

### New Platform Feature

1. Define an abstract interface in `src/platform/` (or the relevant component)
2. Implement per-platform in `src/platform/linux/`, `src/platform/darwin/`, `src/platform/windows/`, `src/platform/posix/`
3. Inject via constructor — never `#ifdef` platform checks in business logic

---

## Workflow (post-implementation checklist)

1. Run `clang-format` on added/changed C++ files
2. Run `endo format` on added/changed `.endo` files
3. Run the full test suite: `ctest --preset clang-debug`
4. Update the relevant roadmap file(s):
   - `ROADMAP.md` — general features and milestones
   - `ROADMAP-Language.md` — language feature implementation status
   - `ROADMAP-LSP.md`, `ROADMAP-DAP.md`, `ROADMAP-AGENT.md`, etc. — if applicable
5. Extend documentation in `docs/` for any language, CLI, or user-facing changes
6. Execute `/simplify` to reduce code duplication and quality issues
   - If the simplify command finds issues that are out of scope, then **ask** the user whether or not to address them. If they say yes, then address them and include the changes in the PR. If they say no, then ignore them and move on.
7. In the summary, include:
   - Performance impact assessment (if any)
   - Risk assessment
   - Code coverage results
