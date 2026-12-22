# Endo as a strict, dependently typed, verifiable language

Status: approved · 2026-12-22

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

- **No silent pass.** If the solver gives up, times out or is missing, `endo check` fails.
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

Every `.endo` file is strict. The prompt stays lenient, but in syntax only: it has the same types
and number names as files, and needs no effects or contracts. Calling a strict function from the
prompt checks its `requires` at run time. **(call: what lenient means)**

What decides strictness is being run as a program, not the file suffix: a script without `.endo` in
its name and a program read from standard input are strict too. `endo -c "…"` and the playground
count as prompt input.

**Kinds of files. (call)**

| Kind | Which | Rules |
|---|---|---|
| Module | PascalCase file name | Can be imported, not run. Exports everything not `private`. Top-level code must be pure and must end. |
| Session file | `init.endo`, `.local-env.endo`, completers | Runs at a set moment. Definitions in the first two reach the prompt. |
| Script | any other file | Can be run, not imported. No exports. |

- Session files and scripts have a `uses` line for their top-level code; a module has none, so
  importing it can never do anything.
- `source file` is prompt-only and lets the file's definitions reach the prompt. Files use `import`
  instead of `source` and `run_script`.

**Visibility.** A file sees only its own definitions, its imports and the standard library. It
never sees prompt definitions or files that happen to be loaded. Completers share code through
modules: `_ssh_hosts.endo` becomes `SshHosts.endo`, and `ssh`, `scp` and `ssh-copy-id` start with
`import SshHosts`. It reads `~/.ssh/config` through the `File` functions instead of running `grep`,
so its function needs only `uses fs.read`.

**Script arguments** are the list `args: list<str>`, which replaces `$1` and friends. **(call)**

**Commands and pipelines.**

- `&` runs a command or a pipeline. Each stage is an external program, a built-in command, or a
  function expression, and **each stage counts only for its own effects**. Only an external program
  needs `uses process`; built-ins and functions run inside Endo and do not count as processes.

  <!-- endo-no-check -->
  ```endo
  & git log --oneline | head -n 5              # process (git); head adds nothing
  & cat notes.txt | grep TODO                  # fs.read and console; both are built-ins
  let log = (& git log --oneline | (lines))?   # process (git); lines is a pure function
  ```

- **What a stage is** never depends on what is in scope: a bare name is a built-in command, or
  else an external program. A function stage is written in parentheses, as `(lines)` is. Otherwise
  `& zip -r a.zip dir` would mean the list function `zip`. A path or a quoted name, such as
  `"grep"`, always means the external program. **(call)**
- A function stage takes the text of the previous stage. If it returns `str`, another `|` may
  follow; if it returns anything else, it must be the last stage. **(call)**
- **Arguments** are bare words, quoted strings, `$"…{expr}…"`, `...list`, and `(expr)` for one
  value, as in `& wc -l (file)`. A value is always passed as exactly one argument. Globs, `~` and
  brace expansion work in bare words; a glob needs `fs.read`. `$VAR`, `${…}`, `$(…)` and backticks
  are errors whose message names the replacement, such as `env "HOME"`. **(call)**
- **Printing or capturing.** `& cmd` as a statement, or as the last line of a function, prints to
  the terminal and yields `result<unit, Error>`. This keeps aliases such as
  `let ll ...args = & exa -l ...args` working, and `let passthrough` is no longer needed. In
  parentheses, or as the value of a `let` or an argument, it captures: `result<str, Error>`, or
  `result<T, Error>` if the last stage is a function returning `T`. Printing needs `console`,
  which `process` includes. **(call)**
- **Failure** of a printing statement propagates as with `?`: a function must return a `result`,
  and a script stops with the command's exit code. `try … with` handles it instead. **(call)**
- `> >> 2> &>` need `fs.write`, `<` needs `fs.read`. `2>&1` and the environment block
  `& { NAME = value } cmd` stay. Here-documents, process substitution, `&&`, `||`, `$?` and
  background jobs are prompt-only. **(call)**

**Built-ins.** `cd`, `rm`, `cp`, `ls`, `ps` and the rest are also available as typed functions in
files. Either way they have their own effects: deleting a file needs `uses fs.write`, not
`uses process`. Structured output recognition of commands such as `docker ps` is prompt-only until
typed functions replace it. `exit n` is allowed only in a script's top-level code. **(call: the last
two sentences)**

### Number types

- Fixed size: `i8`, `i16`, `i32`, `i64`, `u8`, `u16`, `u32`, `u64`, `f32`, `f64`.
- Unlimited: `bigint`.
- `int` and `float` are removed. The error message suggests `i64` and `f64`.
- An unannotated whole number is `i64` unless its use determines another type; an unannotated
  fractional number is `f64`.
- Conversions between number types are always explicit. Widening always succeeds; converting a whole
  number to `f32` or `f64` rounds. Narrowing needs a proof, or uses the
  `option`-returning form: `u8 x` and `tryU8 x`. **(call: the names)**
- `length` returns `i64` and guarantees `0 <= result < 2^62`, so `length xs + 1` needs no extra
  bound. A list or string that would grow larger counts as running out of memory. **(call: the
  upper bound)**
- Division rounds toward zero and `%` takes the sign of the left operand, as today and as in
  WebAssembly.
- A literal takes its type from the type expected at that spot, otherwise the default. **(call)**
- `+ - * / %`, negation and `**` must be proven to stay in range; `/` and `%` also need a non-zero
  divisor, and `**` a non-negative exponent. Where that cannot be proven, name the behaviour:
  `checkedAdd` (returns `option`), `wrappingAdd`, `saturatingAdd`, and the same for the others.
  `checkedSum` is the list version.
- Shifts are new functions, `shiftLeft` and `shiftRight`; the amount must be proven to be at least
  0 and below the type's width. `<<` and `>>` stay function composition. `shiftRight` keeps the
  sign of signed types. **(call: the names and the sign rule)**
- Floating point follows IEEE 754. Not-a-number and infinity are ordinary values and need no
  proof. Conditions on floats are not proven at first; they become runtime checks, which
  `endo check` lists. **(call)**

### Strict typing

- Any type error is a compile error.
- `match` must be exhaustive. Patterns in `let`, parameters and lambdas must always fit; others
  belong in a `match`. **(call: the second sentence)**
- An unused `result` is an error; `ignore` discards one on purpose.
- Disposable values keep today's `let use` / `let manual` rule. One bound by a pattern, as in
  `| Ok fd -> …`, is closed at the end of the arm. `endo check` lists `let manual` next to
  `assume`. **(call)**
- `xs[i]` is new, written without a space; `f [i]` still passes a list to `f`. It must be proven in range. It takes time proportional to `i`, since lists are
  linked. **(call: the cost note)**

### Contracts

<!-- endo-no-check -->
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
- "For all" and "there is" are today's list functions `forall` and `exists`, over lists and ranges.
  There is no other quantifier and no new syntax. **(call)**
- A clause must make sense by itself: `requires 10 / x > 2` is an error unless an earlier clause
  rules out `x == 0`. **(call)**
- `requires` is proven at each call; the body may rely on it. `ensures` is proven for the body;
  callers may rely on it. Callers see only the contract. The exception is pure functions used
  inside clauses: the solver also gets their definition, unfolded a fixed number of steps if they
  are recursive. Built-in list and string functions such as `length` and `@` come with definitions
  for the solver. Lemmas depend on both. **(call)**

### Dependent types

<!-- endo-no-check -->
```endo
type Port = i64 where self >= 1 && self <= 65535

type Vec<'a, n: bigint> = list<'a> where length self == n

let at (xs: list<'a>) (i: i64 where i >= 0 && i < length xs): 'a = xs[i]
let zipSame (xs: Vec<'a, n>) (ys: Vec<'b, n>): Vec<('a, 'b), n> = …
```

- **Conditions:** `T where cond` may appear wherever a type may. `self` names the value; for a
  parameter, its own name works too. Conditions follow the rules for clauses.
- **Dependence:** a parameter's type may mention earlier parameters, a return type may mention all
  of them, and a record field's type may mention earlier fields. **(call: records)**
- **Value parameters:** types may take values, as `n: bigint` does above. They exist only for the
  checker, so `bigint` costs nothing here and `Vec<'a, n + m>` cannot overflow. They are inferred
  at the call where possible. Two such types match if the solver proves the values equal. A name
  that is not in scope, such as `n` in `zipSame`, is introduced by the signature. **(call)**
- **Type variables** such as `'a` may be used in function signatures, which is new.
- **Inline conditions** do not create a new type. An `i64 where …` can be used as an `i64`; the
  other direction needs a proof. A `where` on a parameter means the same as a `requires`.
- **Named types** with `where`, such as `Port`, are types of their own. `Port x` constructs with a
  proof and `tryPort x` returns an `option`. Going back needs nothing: a `Port` can be used as an
  `i64` and a `Vec` as a `list`, because that never loses a guarantee. The result of `p + 1` is an
  `i64`.
- **Containers:** a list of a conditioned type can be used as a list of the base type. A `ref`
  cannot, because someone could then write a value that breaks the condition. **(call)**
- **Function types** may carry conditions and effects: `(i: i64 where i >= 0) -> str uses net`.
  Passing a function with a stricter condition than expected needs a proof. **(call)**
- **Lambdas over lists:** in `map`, `filter`, `fold` and the like, the checker knows that the
  lambda's argument is an element of the list, and `filter` guarantees its condition for every
  element. So `xs |> filter (_ != 0) |> map (fun x -> 100 / x)` is accepted. **(call)**
- **Recursive types** may not contain themselves in the argument position of a function, directly or
  through other types. `type Knot = | Knot of (Knot -> i64)` is an error: with it, a program can
  loop forever without any visible recursion, and so prove anything. **(call)**
- **Inference:** plain types are inferred as today. Conditions are never inferred; they are
  written by the author.
- **Erasure:** conditions and value parameters do not exist at run time, except as runtime checks
  where something is not proven.

### Lemmas

<!-- endo-no-check -->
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
- Calls to a lemma are removed from the running program only if the lemma and everything it calls
  are fully proven and contain no `assume`. Otherwise the call stays, with its runtime checks.
- A pure function that returns `unit` without an `ensures` does nothing, and is a warning.
  **(call)**

### Effects

<!-- endo-no-check -->
```endo
let loadConfig (path: str): result<Config, Error>
    uses fs.read
  = …
```

- Effects, with the built-ins that are not obvious: **(call: the table)**

  | Effect | Covers |
  |---|---|
  | `console` | terminal input and output, the clipboard (`clip`) |
  | `fs.read`, `fs.write` | files and directories |
  | `net` | network access |
  | `process` | starting programs, `timeout`, signalling (`kill`, `pkill`) |
  | `env` | environment variables, working directory (`cd`, `pwd`), user, host and process queries (`whoami`, `hostname`, `ps`) |
  | `clock`, `random` | time and random numbers |
  | `state` | shared mutable data, see below |
  | `diverge` | may never finish |

- A built-in has one fixed set of effects, whatever its flags. **(call)**
- An exported function without `uses` is pure. A function may only call functions whose effects it
  declares.
- `private` functions and functions in a script or session file may leave effects to inference; the inferred
  effects still count for their callers. A script declares the effects of its top-level code,
  including everything it calls, in a `uses` line before its first statement.
- `process` implies every other effect, including `diverge`, because a program can do anything
  and may never finish.
- `state` covers reading or writing a `ref` the function did not create itself, any top-level
  `let mut`, and shell properties such as the prompt preset. **(call)**
- **Functions as arguments:** a function that only calls its argument takes on that argument's
  effects, without extra syntax; `map` is an example. An argument that is stored, returned or
  captured by a lambda has exactly the effects written in its type, and none if none are written.
  **(call)**
- **Callbacks:** registering one, as `Completion.register` does, requires the registering code to
  declare the callback's effects. **(call)**
- **`lazy` and `seq`** bodies must be pure. A `lazy` body must end. A `seq` may be endless, so
  anything that runs one (`for`, `take`, `toList`, `each`) has the effect `diverge`. **(call)**
- Isoline can enforce part of this at run time, for a whole program and not per function. It always
  grants clocks and random numbers.

### Loops and recursion

<!-- endo-no-check -->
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
- `for` over a list or range always ends and needs no `decreases`.
- Recursive functions carry `decreases` in the signature. The compiler finds it by itself for
  structural recursion on lists and unions and for a parameter counting down to a bound.
- Mutual recursion needs a `decreases` on each function, over the same measure. **(call)**
- Inside its own body, a recursive function may only be called, or passed on as a value, where its
  measure is shown to be smaller. **(call)**
- Code that may not end declares `uses diverge`.

### `assert` and `assume`

- `assert cond` is proven where it stands; later code may rely on it.
- `assume cond because "reason"` is not proven. It is checked at run time and stops the program
  with the reason if false. **(call: the runtime check)**

### Exported functions

Exported functions spell out parameter types, return type, effects and contracts. Every top-level
binding of a module is exported unless it is `private`, as today. Scripts that are run rather than
imported have no exports. `.endoi` signature files, hand-written today, are generated by
`endo check --signatures`. They carry effects, conditions and contracts, and are what a reviewer
reads. **(call: scripts and `.endoi`)**

### Mutable state

These rules close ways to change data, or to loop, behind the checker's back. **(call: all)**

- `let mut` locals are tracked exactly. A lambda or nested function cannot capture one; use a `ref`.
- Two `ref`s may be the same cell. Writing to one therefore forgets what is known about every `ref`
  of that type, except the value just written.
- After any call with the effect `state`, nothing is known about any `ref` or top-level `let mut`.
- A `ref` or top-level `let mut` cannot hold a function, or a type containing one. Otherwise a
  function could call itself through it without counting as recursive.

### When a runtime check fails

A failed check ends the running script or the current prompt command, never the shell. A failing
completer offers no completions. `let use` cleanup and `finally` blocks run; `try … with` cannot
catch it. **(call)** The Isoline port has to implement this with WebAssembly exceptions, since a
trap would skip the cleanup.

### New syntax

New: `uses`, `requires`, `ensures`, `decreases`, `invariant`, `assert`, `assume … because`, `where`
on types, `type X = T` aliases with a condition, value parameters on types, `'a` in signatures,
effects in function types, `xs[i]`, `(expr)` as a command argument or stage, `args`, and the number
type names. The new words are reserved only in the positions described above. **(call)**

## `endo check`

A new command that checks files without running them, and replaces today's `endo --check` flag at the
switch. It prints errors, then a report of every `assume`, `let manual`, float check, and
declared or inferred `process`. `--forbid assume` turns the first into an error, for use in CI.
Until verification lands, it also counts the duties not yet proven. A project file for such settings
is designed with verification, which needs one to pin the solver. **(call: the details)**

## The typed tree

The checker's result, and the agreed input for the Isoline port and the verifier:

- resolved names and a type for every expression, with number sizes
- types that can contain expressions, so level 2 can be added later
- effects, contracts, invariants and measures
- a mark on each place that needs a proof, saying what must hold and whether it is proven. The kinds
  of marks are a closed list, each with the runtime check that code generation emits if it is not
  proven
- source locations
- no CoreVM types and no reference to the untyped syntax tree

It comes with a readable text form, so that the port can write tests before the checker exists, and
with the **built-in catalogue**: name, type, effects and contract of every built-in. The checker
accepts exactly what the catalogue lists, and the port implements exactly that. Later changes to
either are agreed between both sessions in a pull request of their own. **(call)**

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
- A project pins solver and version, and limits are counted in solver steps rather than seconds, so
  that the same code passes or fails on every machine as far as possible. The version Endo ships is
  the default for the pin. **(call)**
- **Checking and running are separate.** `endo check` runs the solver and fails on anything
  unproven. Running a file never starts the solver: it uses saved results, and keeps a runtime check
  for everything else. Type, effect and exhaustiveness errors always prevent running.
- Results are saved, keyed by obligation, solver identity and limits. Someone who can edit them can
  fake a proof, so CI runs `endo check --fresh`, which ignores them. **(call)**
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

### Solver trial

On 2026-12-22, 26 hand-translated questions were put to Z3 5.4.1: the examples in this document, small
functions in the style of `examples/`, and deliberately wrong versions. Findings:

- **How list functions are described to Z3 matters most.** Given as general rules ("for all lists …"),
  valid code was proven, but all wrong code tried came back "unknown", without a failing input. Given as
  recursive definitions, plus basic facts about each list in the question (its length is in range, and
  is 0 only if it is empty), all 15 valid questions were proven and all 10 wrong ones got a failing
  input. The adapter uses the second form.
- Simple questions took about 10 to 30 ms, including starting Z3. A product of three sums took 2 s.
- **Z3's own step limit is not enough.** One question ran past it until it was killed. The adapter also
  needs a hard time limit, which counts as `Unknown`.
- **Contradictory conditions prove anything.** `requires n > 5 && n < 3` made every claim in the
  function hold. `endo check` therefore reports a `requires`, type condition or `assume` that can never
  be true as an error. **(call)**
- Plain accumulators, as in `factorial` and `fib` in `examples/recursion.endo`, do need a bound or a
  `checked…` operation, as expected.

Not tried: strings, floats, unions, generic lists, function arguments with conditions, and questions as
large as real functions produce.

## Stages

Separate projects, each with its own plan.

0. **Solver trial.** Done; see Solver trial below.
1. **Strict front end (this project)**, as three plans:
   1. The typed tree with its text form, merged first and on its own; then parser, plain types, number
      sizes, exhaustiveness, visibility, `endo check`, and a checker-only mode in endo-test.
   2. Effects, commands and pipelines, and the built-in catalogue.
   3. Contracts, dependent types, lemmas, measures and proof marks; the formatter; new documentation.
2. **Isoline port (parallel session, own design).** Generates code from the typed tree, implements the
   catalogue, and emits a runtime check for each unproven place.
3. **Verification.** The verifier, the solver interface and Z3. It needs only stage 1.
4. **The switch.** Needs stages 2 and 3. A front end that turns prompt input into the typed
   tree; the converter; conversion of tests, completers and examples; LSP support. Then the old
   pipeline goes away. This belongs to this project, not to the port.

**The first implementation plan covers 1.1 only.** Every recursive function and loop needs a measure,
found or written, or `uses diverge` as soon as 1.3 is done.

Until the switch:

- Existing scripts run exactly as today, on CoreVM.
- Code in the new syntax can be checked but **not run**. Running such a file gives an error that says
  so.
- `endo -o program.wasm` stays as it is; it is switched off or replaced as part of the port.

The full promise, "cannot crash", holds for a file that `endo check` accepts once the switch is done.

### Migration

- About 1,880 `.endo` files exist, about 1,850 of them under `tests/`. They are converted once, at the
  switch, when verification already works, so nothing has to be converted twice. Tests of prompt
  syntax move to a test mode that runs prompt input. A converter does the mechanical part. **(call)**
- Stage 1 delivers its own tests as `.endo` files in a folder of their own, and converts the
  completers and examples there as a check that the language is usable. CI's formatting check skips
  that folder until the formatter knows the new syntax. **(call)**
- New documentation pages are marked as not yet runnable and excluded from `check-doc-snippets`. They
  replace the current pages at the switch. **(call)**

## Left to the builder

The strict parser and its syntax tree are new and free of CoreVM types. The existing ones hold CoreVM
types, and new node kinds in the existing tree would force changes to the code generator, which is off
limits. The lexer may be shared. **(call)** Beyond that:

- The data structures of the typed tree and the representation of effects.
- The exhaustiveness algorithm and error wording.
- Where the CoreVM-free descriptions of built-in functions live. Today's tables use CoreVM types;
  avoid keeping two hand-written lists longer than necessary.
- How stage 1 is split into reviewable pull requests. The main branch must stay green throughout.
