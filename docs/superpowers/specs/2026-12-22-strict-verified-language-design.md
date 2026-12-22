# Endo as a strict, dependently typed, verifiable language

Status: design, awaiting approval · 2026-12-22

Items marked **(call)** were filled in by the author of this document rather than decided by
the project owner. Everything else was agreed in conversation.

## Intent

Endo started as a shell with scripting. It is to become a general-purpose, F#-like language that
targets WebAssembly through Isoline (the WebAssembly runtime in `contour-terminal/isoline`), and
later native code through Isoline as well. The shell becomes one program built on the language.

Safety comes first. More and more code is written by AI agents, and an agent must not be able to
introduce a bug or a security hole unnoticed. The language must serve people writing by hand just
as well, and stay convenient at the shell prompt. The central idea: **a function states what it
promises, the compiler proves it or rejects the program, and a reviewer reads the promises instead
of the whole implementation.**

Endo has no users beyond people the owner knows, so breaking changes are acceptable.

## Goals

- A verified `.endo` file cannot crash through division by zero, out-of-range access, integer
  overflow or an unmatched `match`.
- Types can mention values: sizes, ranges, and relations between arguments.
- Authors can state and prove what a function returns.
- A signature shows what a function may touch (files, network, processes, …).
- Every unproven assumption can be listed, and rejected, by one command.
- Failures name the location, a failing input where the solver gives one, and a possible fix.
- The solver can be replaced without touching the language or the rest of the compiler.

## Non-goals

- Proving the compiler, the solver or Isoline correct. All of them are trusted.
- Ruling out running out of memory or stack, timing problems, or side channels.
- Proving anything about external commands. Their output is untrusted input.
- Types computed by programs (`match k with | Number -> i64 | Text -> str` as a type). The design
  leaves room for them; see Dependent types.
- A separate proof language, borrow checking or separation logic.
- The Isoline port. It is a parallel project with its own design; see Stages.

## Anti-goals

- **No silent pass.** If the solver gives up, times out or is missing, that is an error.
- **No quiet escape hatch.** There is no "unsafe file" switch. `assume` is the only way round a
  proof, and it is always reported by `endo check`.
- **No second dialect in files.** Bash-style syntax does not survive in `.endo` files.
- Contracts must be readable without knowing logic or the solver.
- Nobody has to write a dependent type or a contract at the prompt.

## Constraint: do not touch CoreVM

The switch to Isoline runs in a parallel session. This project must not change:

- `src/CoreVM/`
- `src/endo-language/codegen/`, `CompileToIR.*`, `CompileToWasm.*`, `wasm_bridge.cpp`
- how the shell in `src/shell/` runs programs

The two projects meet at one place, the **typed tree** (below). It contains no CoreVM types.

## Inspiration: Rattle

[Rattle](https://github.com/anthropics/rattle) (Apache-2.0, an unmaintained research preview) is a
Rust-like, dependently typed language whose programs are proven down to machine code.

| Taken from Rattle | In Endo |
|---|---|
| Review contracts, not proofs | Contracts are part of the signature |
| Assumptions are reported | `endo check` lists every `assume` |
| Operators create proof duties | `/`, `%`, `+`, `-`, `*`, shifts, indexing, narrowing |
| Clauses use exact mathematics | `requires a + b <= 100` cannot overflow |
| Type invariants | `type Port = i64 where …` |
| IO is off unless declared | `uses` |
| Values that must be consumed | Unused `result`s and unclosed resources are errors |

Not taken: the proof assistant, linear types and borrow checking in general, machine-code proofs,
and its rule that a build without proofs has no guarantees. Endo keeps runtime checks wherever a
proof has not been done.

F\*, Dafny and Liquid Haskell are the closer models for how contracts and types work.

## Approaches

**How things get proven**

- **A. An existing SMT solver (Z3).** Automatic; can prove contracts about results; can often show
  a failing input. A large dependency that must be shipped and trusted, and it sometimes gives up
  on valid code.
- **B. Our own small checker.** No dependency and predictable, but most contracts about results
  are out of reach.
- **C. Written proofs, as in Rattle.** Almost no limit to what can be proven, but needs a second
  language that suits agents better than people.

**Picked: A, behind an injected interface**, so that cvc5 or our own checker can replace Z3 later.

**How far dependent types go**

- **Level 1.** Types mention values, and the solver checks the conditions.
- **Level 2.** Types are also computed by programs, as in F\* and Lean. More expressive, but it
  needs more annotations and a much larger trusted checker, and does not make ordinary programs
  safer.

**Picked: level 1 plus lemmas**, with the typed tree kept open for level 2.

**Where strictness starts:** every `.endo` file (picked), or files that opt in with a header.
Opt-in makes unsafe the default and lets an agent leave the header out.

**What strict code must prove without contracts:** nothing extra; that it cannot crash (picked);
or a contract on every public function. The first keeps verification a niche feature, the last is
too heavy for everyday programs.

**What an unannotated whole number is:** `i64` (picked) or an unlimited integer. `i64` is fast and
maps directly to WebAssembly, at the price of sometimes having to deal with overflow.

**What shell commands files keep:** `&` for programs and pipelines, with built-ins counted by their
own effects and also available as typed functions (picked), or everything `&` accepts today. The second is less work, but hides what a
file really touches.

## The language

### Files and the prompt

Every `.endo` file is strict, including `init.endo`, `.local-env.endo`, sourced files, completers
and imported modules. The prompt stays lenient. `endo -c`, piped input and the playground count as
prompt input. **(call: the last sentence)**

The prompt is lenient in syntax only. It has the same types and number names as files, but needs
no effects or contracts. Calling a strict function from the prompt checks its `requires` at run
time. **(call)**

**Visibility.** A file sees only its own definitions, its imports and the standard library. It
never sees prompt definitions or files that happen to be loaded. The prompt sees what `init.endo`
defines. Completers share code through modules: `_ssh_hosts.endo` becomes `SshHosts.endo`, and
`ssh`, `scp` and `ssh-copy-id` start with `import SshHosts`. It reads `~/.ssh/config` through the
`File` functions instead of running `grep`, so it needs only `uses fs.read`.

**Commands and pipelines.**

- `&` runs a command or a pipeline. Each stage is an external program, a built-in, or a function
  expression, and **each stage counts only for its own effects**. Only an external program needs
  `uses process`; built-ins and functions run inside Endo and do not count as processes.

  ```endo
  & git log --oneline | head -n 5        # process (git); head adds nothing
  & git log --oneline | lines            # process (git); lines is a pure function
  & cat notes.txt | grep TODO            # fs.read and console; both are built-ins
  ```

- The compiler decides what a stage is, never the running program. It looks for a built-in command
  first, then a function in scope; anything else is external. So `| head -n 5` is the command, not
  the list function `head`. A path or a quoted name, such as `/usr/bin/grep` or
  `"grep"`, always means the external program. **(call)**
- A built-in that starts programs itself, such as `timeout`, has the effect `process`. **(call)**
- A function stage takes the text of the previous stage. If it returns `str`, another `|` may
  follow; if it returns anything else, it must be the last stage. **(call)**
- Redirects count too: `> file` needs `fs.write` and `< file` needs `fs.read`. **(call)**
- Arguments are bare words, quoted strings, `$"…{expr}…"` and `...list`. `$VAR`, `${…}`, `$(…)`
  and backticks are errors whose message names the replacement, such as `env "HOME"`. **(call)**
- `& cmd` in expression position captures output: `result<str, Error>`. If the last stage is a
  function returning `T`, it is `result<T, Error>`, so
  `(& git log --oneline | lines)? |> take 5` works. **(call: the function case)**
- `& cmd` as a statement prints to the terminal, which needs `console` (`process` includes it). If
  it fails, the failure propagates as with `?`:
  a function must return a `result`, and a script stops with the command's exit code. `try … with`
  handles it instead. **(call)**
- `&&`, `||` and background jobs are prompt-only. **(call)**

**Built-ins.** `cd`, `rm`, `cp`, `ls`, `ps` and the rest are also available as typed functions in
files. Either way they have their own effects: deleting a file needs `uses fs.write`, not
`uses process`. The structured output
recognition of commands such as `docker ps` is prompt-only until typed functions replace it.
`exit n` is allowed only in a script's top-level code. **(call: the last two sentences)**

### Number types

- Fixed size: `i8`, `i16`, `i32`, `i64`, `u8`, `u16`, `u32`, `u64`, `f32`, `f64`.
- Unlimited: `bigint`.
- `int` and `float` are removed. The error message suggests `i64` and `f64`.
- An unannotated whole number is `i64` unless its use determines another type; an unannotated
  fractional number is `f64`.
- Conversions are always explicit. Widening always succeeds. Narrowing needs a proof, or uses the
  `option`-returning form: `u8 x` and `tryU8 x`. **(call: the names)**
- `length` returns `i64` and guarantees `result >= 0`.
- `+ - * / %`, negation and `**` must be proven to stay in range; `/` and `%` also need a non-zero
  divisor, and `**` a non-negative exponent. Where that cannot be proven, name the behaviour:
  `checkedAdd` (returns `option`), `wrappingAdd`, `saturatingAdd`, and the same for the others.
  `checkedSum` is the list version.
- Shifts are new functions, `shiftLeft` and `shiftRight`; the amount must be proven to be at least
  0 and below the type's width. `<<` and `>>` stay function composition. `shiftRight` keeps the
  sign of signed types. **(call: the names and the sign rule)**
- Floating point follows IEEE 754. Not-a-number and infinity are ordinary values and need no
  proof. Conditions on floats are not proven at first; they become runtime checks. **(call)**

### Strict typing

- Any type error is a compile error.
- `match` must be exhaustive.
- An unused `result` is an error; `ignore` discards one on purpose.
- Disposable values keep today's `let use` / `let manual` rule. `endo check` lists `let manual`
  next to `assume`. **(call)**
- `xs[i]` is new. It must be proven in range. It takes time proportional to `i`, since lists are
  linked. **(call: the cost note)**

### Contracts

```endo
let clampIndex (i: i64) (n: i64): i64
    requires n > 0
    ensures result >= 0 && result < n
  = if i < 0 then 0 elif i >= n then n - 1 else i

let average (xs: list<i64>): option<i64>
    requires xs != []
  = match checkedSum xs with
    | Some total -> Some (total / length xs)
    | None -> None
```

- Order between signature and `=`: `uses`, `requires`, `ensures`, `decreases`. `requires` and
  `ensures` may be repeated. **(call)**
- `result` names the return value inside `ensures`. The type `result<T, E>` is unaffected.
- Clauses are Endo `bool` expressions without effects. They may call only pure functions that are
  shown to end.
- Integers inside clauses are exact and unlimited, whatever their type outside, and different
  integer types may be mixed. Passing such a value to a function that takes a fixed-size type
  must be proven in range. **(call: the last sentence)**
- `forall` and `exists` over lists and ranges are the only quantifiers. **(call)**
- `requires` is proven at each call; the body may rely on it. `ensures` is proven for the body;
  callers may rely on it. Callers see only the contract, except that pure non-recursive functions
  are unfolded inside clauses. **(call)**

### Dependent types

```endo
type Port = i64 where self >= 1 && self <= 65535

type Vec<'a, n: i64> = list<'a> where length self == n

let nth (xs: list<'a>) (i: i64 where i >= 0 && i < length xs): 'a = xs[i]
let zip (xs: Vec<'a, n>) (ys: Vec<'b, n>): Vec<('a, 'b), n> = …
```

- **Conditions:** `T where cond` may appear wherever a type may. `self` names the value; for a
  parameter, its own name works too. Conditions follow the rules for clauses.
- **Dependence:** a parameter's type may mention earlier parameters, a return type may mention all
  of them, and a record field's type may mention earlier fields. **(call: records)**
- **Value parameters:** types may take values, as `n: i64` does above. They are inferred at the
  call where possible. Two such types match if the solver proves the values equal.
- **Inline conditions** do not create a new type. An `i64 where …` can be used as an `i64`; the
  other direction needs a proof. A `where` on a parameter means the same as a `requires`.
- **Named types** with `where`, such as `Port`, are types of their own. `Port x` constructs with a
  proof, `tryPort x` returns an `option`, and `i64 p` converts back. The same holds for `Vec`:
  `list v` gives the plain list. **(call: `tryPort`, and applying this to `Vec`)**
- **Function types** may carry conditions and effects: `(i: i64 where i >= 0) -> str uses net`.
  Passing a function with a stricter condition than expected needs a proof. **(call)**
- **Inference:** plain types are inferred as today. Conditions are never inferred; they are
  written by the author.
- **Erasure:** conditions and value parameters do not exist at run time, except as runtime checks
  where something is not proven.

### Lemmas

```endo
let rec lengthAppend (xs: list<'a>) (ys: list<'a>): unit
    ensures length (xs @ ys) == length xs + length ys
  = match xs with
    | [] -> ()
    | _ :: rest -> lengthAppend rest ys
```

- A lemma has no keyword of its own: it is a pure function that returns `unit` and has an
  `ensures`. Calling it gives the solver the stated fact.
- Its body is checked like any other. Recursion works as proof by induction, so it must be shown
  to end; `uses diverge` is not allowed on a lemma.
- Calls to lemmas are removed from the running program once proven.
- A pure function that returns `unit` without an `ensures` does nothing, and is a warning.
  **(call)**

### Effects

```endo
let loadConfig (path: str): result<Config, Error>
    uses fs.read
  = …
```

- Effects: `console`, `fs.read`, `fs.write`, `net`, `process`, `env`, `clock`, `random`, `state`,
  `diverge`. **(call: `clock`, `random`, `state`)**
- An exported function without `uses` is pure. A function may only call functions whose effects it
  declares.
- `private` functions and functions in a script may leave effects to inference; the inferred
  effects still count for their callers. A script declares the effects of its top-level code,
  including everything it calls, in a `uses` line before its first statement.
- `process` implies every other effect, including `diverge`, because a program can do anything
  and may never finish.
- `state` covers reading or writing a `ref` that outlives the call and any module-level `let mut`,
  including shell properties such as the prompt preset. **(call)**
- Higher-order functions such as `map` take on the effects of the function passed to them, without
  extra syntax. Function values stored in records, returned, or registered as callbacks carry
  their effects in their type. **(call)**
- Isoline may later enforce the same list at run time.

### Loops and recursion

```endo
let gcd (a: i64) (b: i64): i64
    requires a > 0 && b >= 0
    ensures result > 0
  =
    let mut x = a
    let mut y = b
    while y > 0 do
        invariant x > 0 && y >= 0
        decreases y
        let next = x % y
        x <- y
        y <- next
    x
```

- `invariant` and `decreases` are the first lines of a loop body. They and `assert` may read
  `let mut` variables; `requires`, `ensures` and types may not.
- `for` over a list or range always ends and needs no `decreases`. `for` over a `seq` needs
  `uses diverge` unless the sequence is bounded with `take`. **(call)**
- Recursive functions carry `decreases` in the signature. The compiler finds it by itself for
  structural recursion on lists and unions and for a parameter counting down to a bound.
- Mutual recursion needs a `decreases` on each function, over the same measure. **(call)**
- Code that may not end declares `uses diverge`.

### `assert` and `assume`

- `assert cond` is proven where it stands; later code may rely on it.
- `assume cond because "reason"` is not proven. It is checked at run time and stops the program
  with the reason if false. **(call: the runtime check)**

### Exported functions

Exported functions spell out parameter types, return type, effects and contracts. Every top-level
binding of a module is exported unless it is `private`, as today. Scripts that are run rather than
imported have no exports. `.endoi` signature files carry effects, conditions and contracts, and are
what a reviewer reads. **(call: scripts and `.endoi`)**

### Mutable state

`let mut` locals are tracked exactly. After any call with the effect `state`, nothing is known
about the contents of a `ref` or a module-level `let mut`. **(call)**

### When a runtime check fails

A failed check ends the running script or the current prompt command, never the shell. A failing
completer offers no completions. `let use` cleanup and `finally` blocks run; `try … with` cannot
catch it. **(call)** The Isoline port has to implement this.

### New syntax

New: `uses`, `requires`, `ensures`, `decreases`, `invariant`, `assert`, `assume … because`, `where`
on types, `type X = T` aliases with a condition, value parameters on types, `xs[i]`, and the number
type names. The new words are reserved only in the positions described above. **(call)**

## `endo check`

A new command that checks files without running them. It prints errors, then a report of every
`assume`, every `let manual` and every `uses process`. `--forbid assume` turns the first into an
error, for use in CI. Until verification lands, it also counts the duties not yet proven.
A project file for such settings is designed with verification, which needs one to pin the solver.
**(call: the details)**

## The typed tree

The checker's result, and the agreed input for the Isoline port and the verifier:

- resolved names and a type for every expression, with number sizes
- types that can contain expressions, so level 2 can be added later
- effects, contracts, invariants and measures
- a mark on each place that needs a proof, saying what must hold and whether it is proven; code
  generation emits a runtime check for each unproven one
- source locations
- no CoreVM types and no reference to the untyped syntax tree

It is a new component, written from scratch. Today's inference pre-pass ignores most errors, skips
loops and shell statements, and only reports types per function, so it cannot be tightened into
this. It stays as it is for today's pipeline.

## The verifier

- Turns each marked place into an *obligation*: the known facts, the claim, the source location.
- Hands obligations to an injected solver interface that speaks Endo's terms, not Z3's:

```cpp
/// Decides whether an obligation holds.
class Solver
{
  public:
    virtual ~Solver() = default;

    /// Name and version, part of every cached result.
    [[nodiscard]] virtual SolverIdentity identity() const = 0;

    /// @return Proven, Disproven with an example, or Unknown with a reason.
    [[nodiscard]] virtual std::expected<Verdict, SolverError> check(Obligation const& obligation,
                                                                    SolverLimits const& limits) = 0;
};
```

- The first adapter writes SMT-LIB 2 and runs Z3 as a separate process through the injected
  `ProcessManager`. cvc5 reads the same format. **(call: separate process)**
- `Unknown` and `SolverError` are both errors, worded differently from `Disproven`.
- A project pins solver and version, so the same code passes or fails on every machine. Limits are
  counted in solver steps rather than seconds for the same reason. **(call: steps)**
- Results are saved, keyed by obligation, solver identity and limits, so an unchanged script is
  not proven again at each start. They are trusted like build output. **(call)**
- Endo ships one fixed Z3 version (MIT licence). The decision under Approaches justifies this new
  dependency.
- Tests inject a scripted fake solver; a smaller set runs against the real one.

An error looks like this:

```
error: this division may divide by zero
  | Some total -> Some (total / length xs)
                              ^
  fails for: xs = []
  fix: add `requires xs != []`, or handle the empty list
```

## Stages

Separate projects, each with its own plan.

1. **Strict front end (this project).** The typed tree definition comes first and is merged on its
   own, so the Isoline session can start against it. Then the strict syntax, the checker (types,
   number sizes, exhaustiveness, effects, visibility, unused results), and `endo check`.
   Every recursive function and loop must already have a measure, found or written, or declare
   `uses diverge`, so that verification does not force a second conversion.
2. **Isoline port (parallel session, own design).** Generates code from the typed tree, with a
   runtime check for each unproven place. It ends with the **switch**: `.endo` files run through
   the strict front end, and the old pipeline goes away.
3. **Verification.** The verifier, the solver interface and Z3. It needs only stage 1, so it can
   run before or beside stage 2.

**The first implementation plan covers stage 1 only.**

Until the switch:

- Existing scripts run exactly as today, on CoreVM.
- Code in the new syntax can be checked but **not run**. The strict syntax is accepted only by
  `endo check`; running such a file gives an error that says so.
- `endo -o program.wasm` stays as it is; it is switched off or replaced as part of the port.

The full promise, "cannot crash", holds only once both stages 2 and 3 are done.

### Migration

- About 1,880 `.endo` files exist, about 1,850 of them under `tests/`. They are converted for the
  switch, not in stage 1. Tests of prompt syntax move to a test mode that runs prompt input.
- Stage 1 delivers its own tests as `.endo` files, through a new endo-test mode that runs the
  checker only. **(call)**
- Stage 1 also converts the completers and examples into a separate folder, as a check that the
  language is usable. They replace the originals at the switch. **(call)**
- A converter for the mechanical part (`int` to `i64`, adding `uses`, …) is written for the switch,
  not in stage 1. **(call)**
- The strict language is documented on new pages under `docs/language/`, marked as not yet
  runnable, and replaces the current pages at the switch. **(call)**

## Left to the builder

- The data structures of the typed tree and the representation of effects.
- Whether the strict syntax is a mode of the existing parser or a separate one.
- The exhaustiveness algorithm and error wording.
- Where the CoreVM-free descriptions of built-in functions live. Today's tables use CoreVM types;
  avoid keeping two hand-written lists longer than necessary.
- How stage 1 is split into reviewable pull requests. The main branch must stay green throughout.
