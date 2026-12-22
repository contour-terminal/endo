# Endo as a strict, verifiable language

Status: design, awaiting approval · 2026-12-22

Items marked **(call)** were filled in by the author of this document rather than decided by
the project owner. Everything else was agreed in conversation.

## Intent

Endo started as a shell with scripting. It is to become a general-purpose, F#-like language that
targets WebAssembly through Isoline, and later native code through Isoline as well. The shell
becomes one program built on the language.

Safety comes first. More and more code is written by AI agents, and an agent must not be able to
introduce a bug or a security hole unnoticed. The language must serve people writing by hand just
as well. The central idea: **a function states what it promises, the compiler proves it or rejects
the program, and a reviewer reads the promises instead of the whole implementation.**

Endo has no users beyond people the owner knows, so breaking changes are acceptable.

## Goals

- A `.endo` file that compiles cannot crash through division by zero, out-of-range access,
  integer overflow or an unmatched `match`.
- Authors can additionally state and prove what a function returns (`requires` / `ensures`).
- A signature shows what a function may touch (files, network, processes, …).
- Every unproven assumption is visible in the build output.
- Failures name the location, a failing input where the solver gives one, and a possible fix.
- The solver can be replaced without touching the language or the rest of the compiler.

## Non-goals

- Proving the compiler, the solver, CoreVM or Isoline correct. All of them are trusted.
- Ruling out running out of memory or stack, timing problems, or side channels.
- Proving anything about external commands. Their output is untrusted input.
- A proof language, borrow checking or separation logic.
- The Isoline port itself. It gets its own design (see Stages).

## Anti-goals

- **No silent pass.** If the solver gives up, times out or is missing, that is an error.
- **No quiet escape hatch.** There is no "unsafe file" switch. `assume` is the only way round a
  proof, and it is always reported.
- **No second dialect in files.** Bash-style syntax does not survive in `.endo` files.
- Contracts must not need knowledge of logic or of the solver to be read.

## Inspiration: Rattle

[Rattle](https://github.com/anthropics/rattle) (Apache-2.0, an unmaintained research preview) is a
Rust-like language whose programs are proven down to machine code.

| Taken from Rattle | In Endo |
|---|---|
| Review contracts, not proofs | Contracts are part of the signature |
| Assumptions are printed by the build | `assume` report |
| Operators create proof duties | `/`, `%`, `+`, `-`, `*`, shifts, indexing, narrowing |
| Clauses use exact mathematics | `requires a + b <= 100` cannot overflow |
| Type invariants | `type Port = i64 where …` |
| IO is off unless declared | `uses` |
| Values that must be consumed | Unused `result`s and unclosed resources are errors |

Not taken: the proof assistant, linear types and borrow checking in general, machine-code proofs,
and its rule that a build without proofs has no guarantees. Endo keeps runtime checks wherever a
proof has not been done.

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

**Where strictness starts:** every `.endo` file (picked), or files that opt in with a header.
Opt-in breaks nothing, but makes unsafe the default and lets an agent leave the header out.

**What strict code must prove without contracts:** nothing extra; that it cannot crash (picked);
or a contract on every public function. The first keeps verification a niche feature, the last is
too heavy for everyday programs.

**What an unannotated whole number is:** `i64` (picked) or an unlimited integer. `i64` is fast and
maps directly to WebAssembly, at the price of sometimes having to deal with overflow.

## The language

### Files and the prompt

Every `.endo` file is strict, including `init.endo`, sourced files and imported modules. Only the
interactive prompt stays lenient.

In files:

- `$VAR`, `${…}`, `$(…)`, backticks, bash-style control flow and bare commands are errors, with a
  message that names the replacement. **(call)**
- External commands use the existing `&` form: `& git status`. The enclosing function or file
  declares `uses process`. Arguments keep today's word syntax after `&`.
- `$"…{expr}…"` interpolation stays.
- Failure is a value. In expression position, `& cmd` is a `result<str, Error>`. In statement
  position the result must be handled like any other `result`: `?`, `match` or `ignore`. **(call)**

At the prompt, today's syntax keeps working. Calling a strict function from the prompt checks its
`requires` at run time. **(call)**

### Number types

- Fixed size: `i8`, `i16`, `i32`, `i64`, `u8`, `u16`, `u32`, `u64`, `f32`, `f64`.
- Unlimited: `bigint`.
- `int` and `float` are removed. The error message suggests `i64` and `f64`.
- An unannotated whole number is `i64` unless its use determines another type; an unannotated
  fractional number is `f64`.
- Conversions are always explicit. Widening always succeeds. Narrowing needs a proof, or uses the
  `option`-returning form. Both are named after the target type: `u8 x` and `tryU8 x`. **(call)**
- `length` returns `i64` and guarantees `result >= 0`.
- `+ - * / %`, negation and shifts must be proven to stay in range. For cases that cannot be,
  name the behaviour: `checkedAdd` (returns `option`), `wrappingAdd`, `saturatingAdd`, and the
  same for the other operators. `checkedSum` is the list version.
- `**` needs a non-negative exponent, and follows the same overflow rule. **(call)**
- Floating point follows IEEE 754. Not-a-number and infinity are ordinary values and need no
  proof. Contracts on floats are checked at run time only, at first. **(call)**

### Strict typing

- Any type error is a compile error. Today most inference errors are ignored
  (`IRGenerator.cpp`, the inference pre-pass).
- `match` must be exhaustive. Today a `match` with no fitting arm continues after the `match`.
- An unused `result` is an error; `ignore` discards one on purpose.
- Disposable values keep today's `let use` / `let manual` rule. `let manual` is listed in the
  build report next to `assume`. **(call)**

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

- Order between signature and `=`: `uses`, `requires`, `ensures`, `decreases`. Each of the last
  three may be repeated. **(call)**
- `result` names the return value inside `ensures`. The type `result<T, E>` is unaffected.
- Clauses are ordinary Endo `bool` expressions: no effects, no `mut` or `ref` access, and calls
  only to functions that are pure and proven to end. Integer arithmetic in them is exact.
- `forall` and `exists` over lists and ranges are the only quantifiers. **(call)**
- `requires` is proven at each call; the body may rely on it. `ensures` is proven for the body;
  callers may rely on it. Callers see only the contract, never the body, except that pure
  non-recursive functions are unfolded inside clauses. **(call)**
- A function passed as an argument must have no `requires` beyond what the receiving function
  states about it. In the first version, function parameters cannot carry contracts, so only
  functions without `requires` can be passed; wrap others in a lambda that checks. **(call)**

### Type invariants

```endo
type Port = i64 where self >= 1 && self <= 65535
```

- `where` may follow an alias or a record type. In a record, `self.field` names a field.
- Constructing or updating a value must prove the invariant; code receiving one may rely on it.
- `Port x` constructs with a proof; `tryPort x` returns an `option`. **(call)**

### Effects

```endo
let loadConfig (path: str): result<Config, Error>
    uses fs.read
  = …
```

- Effects: `console`, `fs.read`, `fs.write`, `net`, `process`, `env`, `clock`, `random`,
  `diverge`. (`clock` and `random` are a **call**.)
- A function without `uses` is pure. A function may only call functions whose effects it declares.
- A script declares the effects of its top-level code in a `uses` line before its first statement.
  Function declarations carry their own.
- `process` implies every other effect except `diverge`, because a program can do anything. The
  build report says so. **(call)**
- Higher-order functions such as `map` take on the effects of the function passed to them.
  This is inferred and needs no syntax. **(call)**
- Reading or writing a `ref` that escapes the function is the effect `state`. **(call)**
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

- `invariant` and `decreases` are the first lines of a loop body. `for` accepts `invariant`; it
  always ends, so it needs no `decreases`.
- Recursive functions carry `decreases` in the signature. The compiler finds it by itself for
  structural recursion on lists and unions and for a parameter counting down to a bound.
- Mutual recursion needs a `decreases` on each function, over the same measure. **(call)**
- Code that may not end declares `uses diverge`.

### `assert` and `assume`

- `assert cond` is proven where it stands; later code may rely on it.
- `assume cond because "reason"` is not proven. It is checked at run time, stops the program with
  the reason if false, and is listed by every build. **(call: the runtime check)**
- A project can forbid `assume`.

### Exported functions

Exported functions spell out parameter types, return type, effects and contracts. Functions marked
`private` may leave types and effects to inference. Today every top-level binding of a module is
exported unless it is `private`, and that stays. Scripts that are run rather than imported have no
exports. **(call: the last two sentences)**

### Mutable state

`let mut` locals are tracked exactly. After any call that has the effect `state`, nothing is known
about the contents of a `ref`. **(call)**

### New syntax

New: `uses`, `requires`, `ensures`, `decreases`, `invariant`, `assert`, `assume … because`,
`where` on types, and the number type names. These words are reserved only in the positions
described above, so existing identifiers with these names keep working where unambiguous.
**(call)** Everything else in the examples is today's syntax.

## The verifier

- Works on the typed syntax tree, **not** on CoreVM IR, so it survives the move to Isoline.
- Turns each duty into an *obligation*: the known facts, the claim and the source location.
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
- `Unknown` and `SolverError` are both compile errors, worded differently from `Disproven`.
- A project pins solver and version, so the same code passes or fails on every machine. Limits are
  counted in solver steps rather than seconds for the same reason. **(call: steps)**
- Results are saved, keyed by obligation, solver identity and limits. An unchanged script is not
  proven again at each start. The saved results are trusted like build output. **(call)**
- Endo ships one fixed Z3 version (MIT licence). This new dependency is justified by the decision
  under Approaches.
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

These are separate projects, each with its own plan.

1. **Strict core.** Fatal type errors, exhaustive `match`, number types, effects, strict files,
   unused-`result` errors, and the full new syntax. It runs on CoreVM. Contracts, invariants and
   `assert` are parsed, type-checked and **checked at run time**; overflow, division by zero and
   bad indexes stop the program with a clear error. Loops and recursion are not yet proven to end.
   `bigint` is reserved but not yet available; a clause whose own arithmetic leaves the `i64`/`u64`
   range stops the program. **(call)**
2. **Isoline port.** Own design. It must preserve the semantics fixed in stage 1: checked integer
   arithmetic, division and shift rules, IEEE floats, and the effect list as the basis for what a
   guest is granted.
3. **Verification.** The verifier, the solver interface, Z3, termination, saved results and
   `bigint`. Runtime checks that are proven unnecessary disappear.

Until stage 3 the promise "cannot crash" is only "stops with a clear error". Documentation must
say so.

**This document's first implementation plan covers stage 1 only.**

### Migration in stage 1

- About 1,880 `.endo` files exist, about 1,850 of them under `tests/`. Tests of prompt syntax move to a
  test mode that runs the source as prompt input; the others are converted to strict code.
- `init.endo`, completers, examples and `docs/language/` are converted too.
- A converter does the mechanical part (`int` to `i64`, `float` to `f64`, adding `uses`), and
  reports what it cannot convert. **(call)**
- The formatter, the LSP and the grammar in `docs/language/grammar.md` learn the new syntax. The
  grammar page still shows `do … end`, which the language no longer needs; fix that as well.

## Left to the builder

- How types carry size, and how checked arithmetic is encoded in CoreVM.
- The representation of effects in function types.
- The exhaustiveness algorithm, error wording and the converter's design.
- How stage 1 is split into reviewable pull requests. The main branch must stay green throughout.
