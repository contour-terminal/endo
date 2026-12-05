# Per-command environment: `& { NAME = value } program`

Status: design, awaiting approval · 2026-12-04

## Intent

Endo users need to run one external program with extra environment variables without
changing the shell's own environment — what bash spells `JAMES="James Webb" claude`.
The motivating case is a function in the user's `init.endo`:

```endo
let claude-james ...args = & { JAMES = "James Webb" } claude ...args
```

`claude` sees `JAMES=James Webb`; the shell, and every program started afterwards, does not.

Endo has no way to do this today: every environment-changing construct (`let export`,
`export`, `set`) changes the shell's own environment, and every child inherits that
environment verbatim (`SpawnConfig` in `src/platform/Process.hpp` has no environment field).

The bash syntax was rejected as un-endo-like. The chosen form attaches a record-like
environment block to the existing `&` ("run a program") operator, reusing the shape of
endo's record literals.

## Goals

- `& { NAME = expr; NAME2 = expr2 } <command>` runs `<command>` with those variables added to
  (or overriding) the inherited environment, for the processes that command spawns only.
- Values are ordinary endo F# expressions (`MODE = mode`, `DIR = $"{root}/out"`), converted to
  strings the same way `let export` converts them (numbers as decimal, booleans as
  `true`/`false`, strings verbatim).
- Works in statement context (output to the terminal) and expression context
  (`let v = & { A = "1" } printenv A` captures output).
- Works on Windows and POSIX.
- Works inside function bodies, including hyphenated, variadic functions like `claude-james`
  above.

## Non-goals

- Bash prefix syntax (`NAME=value cmd`). It keeps its current meaning: a program called
  `NAME=value`.
- Unsetting a variable for a child (e.g. `{ FOO = None }`). Could be added later.
- Names that are not endo identifiers (e.g. `ProgramFiles(x86)`).
- Scoped environments for endo functions or in-process builtins (options B/C in Approaches).
- An environment block on `exec`. Can follow later using the same plumbing.

## Anti-goals

- The shell's environment must never change, not even temporarily: no set-then-restore. A
  crash, Ctrl+C or concurrent job must not be able to leak the variables into the shell.
- No silent no-ops: if the block cannot apply to what it is attached to, that is an error,
  not ignored.

## Approaches

Considered:

- **A. Environment block after `&`** — `& { JAMES = "James Webb" } claude`. Scoped exactly to
  the spawned processes, values are F# expressions, unambiguous to parse (`{` directly after
  `&` has no meaning today). Costs a new grammar form plus a platform change.
- **B. `withEnv { ... } (fun () -> & claude)` builtin** — no new syntax, but noisy and scopes
  over everything in the lambda, which requires a runtime push/pop of the shell's environment.
- **C. `let export NAME = v in & claude`** — very F#-like, but also scopes over the whole body
  and extends `let … in` to exports.
- Rejected outright: a trailing `& claude --resume with { … }` — bare words after the program
  are its arguments, so `with` collides with real arguments. Bash prefix syntax — not
  endo-like (the user's call).

**Picked: A** (the user's choice, on recommendation): it does exactly "these variables, this one
child", and lives on the operator users already use to run programs.

## Design

### Syntax

```
shell_command_expr := '&' env_block? logical_command
env_block          := '{' env_binding (';' env_binding)* ';'? '}'
env_binding        := IDENT '=' fsharp_expr
```

Newlines may separate bindings as in record literals. `{ }` (empty) is a syntax error.
Duplicate names in one block are a compile error.

### Scope (decided by the designer, flag if wrong)

`&` already wraps a whole logical command — `& a | b && c` (see
`Parser::parseShellCommandExpr`, `Parser.cpp:5272`). The block applies to **every external
process spawned by that `&` expression**: all pipeline stages and all `&&`/`||` branches.
Since stages after `|` are not introduced by their own `&`, per-stage blocks are not
expressible; a user needing different variables per stage writes separate commands.

### Semantics

- The child's environment = the shell's current exported environment, overlaid with the
  block's bindings. On Windows names are matched case-insensitively when overlaying (an
  override of `Path` replaces `PATH`), matching Windows' own semantics.
- Values are evaluated once, left to right, in the enclosing F# scope, before anything spawns.
- **PATH:** if the block binds `PATH`, program lookup for that command uses the overridden
  value, as bash does (`CommandBuilder.cpp:525` currently reads PATH from the shell's `_env`).
- **In-process targets are a compile-time error where detectable, otherwise a runtime
  error:** if the command's program is an inline builtin (`rm`, `cp`, … —
  `findInlineBuiltin`), a directive builtin (`cd`, `export`, …), or resolves to an
  in-process `.endo` script, the block cannot apply. Report
  "environment block applies only to external programs; '<name>' runs inside the shell".
  Compile-time when the name is statically known as a builtin; runtime otherwise
  (e.g. `.endo` script found on PATH). (Endo functions are not a case: `&` never dispatches
  to them — `Parser.cpp:255`.)
- **Mixed commands are allowed (user's decision):** in `& { LC_ALL = "C" } git log | head -3`
  the block applies to every external process the command spawns; in-process builtin stages
  (`head`, `grep`, `sort`, `wc`, `cat`, `echo`, `mkdir`, `tee`, …) simply do not receive it.
  The error above fires only when the command spawns **no** external process at all (every
  program in it is in-process). Builtins that themselves spawn a program — `timeout`
  (`InlineCommands.cpp:2832`) — forward the overlay to that program.
- **Extent is lexical (designer's call, matches bash):** the overlay applies only to the
  processes the command itself spawns. Command substitutions (`$(…)`, `<(…)`) in its
  arguments, and any `&` run by endo functions evaluated for its arguments, do not see it.
  This rules out a shell-side overlay stack; the overlay is passed explicitly to the spawn
  builtins for this command (e.g. `callproc` variants carrying it). Nested blocks therefore
  never interact.
- **Base environment (designer's call):** whatever children inherit today — the OS process
  environment (`lpEnvironment = nullptr` / `environ`). The overlay is merged onto that inside
  the platform `ProcessManager` implementations. No core-cpp change is needed, since this is
  the existing inheritance behaviour plus an overlay, not a new read of the shell's
  environment.
- **Background jobs** (`& { … } server &`) are in scope: the job-control spawn sites
  (`JobControl.cpp:465`, `:554`) honour the overlay too.

### Implementation outline

1. **AST** — `ShellCommandExpr` (`AST.hpp:1536`) gains
   `std::vector<EnvBinding> environment` (`EnvBinding { std::string name; std::unique_ptr<Expr>
   value; SourceLocation location; }`).
2. **Parser** — in `parseShellCommandExpr`, after consuming `&`, while still in F# mode: if the
   current token is `{`, parse env bindings (reuse record-literal field parsing where it fits),
   then leave F# mode for the command as today.
3. **Sema / type inference** — type-check each value; accept any type `let export` accepts;
   duplicate-name and builtin-target diagnostics.
4. **Codegen** — evaluate the bindings into a list of `name=value` strings and make them the
   active "child environment overlay" for the process-spawning builtins called while evaluating
   this command. Exact mechanism is the builder's choice (e.g. new `callproc` variants taking an
   overlay argument, or push/pop of an overlay on a shell-side stack around the command — the
   overlay lives in the shell's spawn state, never in `_env`).
5. **Platform** — `SpawnConfig` gains an optional environment overlay (e.g.
   `std::vector<std::pair<std::string, std::string>>`):
   - Windows (`WindowsProcess.cpp`): build a merged, sorted UTF-16 environment block and pass it
     as `lpEnvironment` (`CREATE_UNICODE_ENVIRONMENT` is already set).
   - POSIX (`Process.cpp`): build a merged `envp` before `fork`, and use `execve` after PATH
     resolution (or `execvpe` where available), instead of `execvp`.
   - All spawn sites reachable from `&` must honour it: `ProcessExecution.cpp:293`,
     `CommandBuilder.cpp:177, 347, 395`, `JobControl.cpp:465, 554`; `Environment.cpp:449` only
     if reachable. Capture (`let v = & …`) goes through `internal.subst_start/end` over the same
     spawn builtins, so it is covered. `platform::captureOutput` (git prompt, completion) is
     not on the `&` path and stays untouched.
6. **Formatter** — `SourceFormatter.cpp` (`ShellCommandExpr` at ~2266): emit
   `& { A = x; B = y } cmd …` on one line; break into one binding per line in record-literal
   style when too long.
7. **Highlighting / LSP** — `ContextAwareTokenizer.cpp`: binding names as variables (or
   properties), values tokenized as F# expressions. Hover/completion on names is optional.
8. **Docs** — `docs/language/command-execution.md` (new subsection near "Quoting the Program
   Path"), `docs/language/grammar.md` (production above), `ROADMAP-Language.md`.
9. **User config** — after the feature lands, add to
   `%APPDATA%/endo/init.endo`:
   ```endo
   let claude-james ...args = & { JAMES = "James Webb" } claude ...args
   ```

### Tests (endo-test, `tests/commands/` or nearest existing category)

- statement form: child sees the variable; `env "JAMES"` in the shell afterwards is `None`.
- capture form: `let v = & { A = "1" } <print-env-var> A` → `"1"`.
- override of an existing exported variable for the child only; shell value unchanged.
- non-string values (int, bool, interpolated string, variable reference).
- pipeline: both stages see the variable.
- mixed pipeline with an inline-builtin stage (`… | head -1`) is accepted and the external
  stage sees the variable; `timeout` forwards the overlay to its child.
- substitution in arguments does not see the variable (lexical extent).
- background job (`& { A = "1" } cmd &`) sees the variable.
- `PATH` override affects program lookup.
- errors: empty block, duplicate name, inline builtin target, directive builtin target.
- hyphenated variadic function forwarding args (`let claude-james ...args = …`).
- formatter round-trip (`endo format --check`).
- Windows: case-insensitive override (`{ Path = … }`).
- Tests need a portable "print env var" child program; the builder picks one that exists in
  CI on all platforms (or adds a tiny test helper executable).

Catch2 unit tests only for the platform environment-block builder (merge, ordering, case
rules).

## Left to the builder

- Exact codegen/runtime mechanism for passing the overlay to spawn sites.
- Whether parsing reuses record-literal internals or a dedicated small parser.
- Child program used in tests.
