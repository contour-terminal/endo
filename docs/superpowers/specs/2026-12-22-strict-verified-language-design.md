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
- A separate proof language or separation logic.
- Not in stages 1 to 4, since a design of its own follows (decided by the owner on 2026-12-24): Endo as a systems
  language too. That means borrow checking, threads without deadlocks and floats that are never not-a-number, beside
  the collected values of today; and limits for effects, such as `fs.write "~/.cache/x"`, and for imports.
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

Not taken: the proof assistant, linear types and borrow checking in general (see Non-goals), machine-code proofs,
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
and number names as files, and nobody has to write effects or contracts. Effects are still inferred,
and checked where the prompt calls strict code. Calling a strict function from the
prompt checks its `requires` at run time. **(call: what lenient means)**

What decides strictness is being run as a program, not the file suffix: a script without `.endo` in
its name and a program read from standard input are strict too. `endo -c "…"` and the playground
count as prompt input.

**Kinds of files. (call)**

| Kind | Which | Rules |
|---|---|---|
| Module | PascalCase file name | Can be imported, not run. Exports everything not `private`. Top-level code must be pure and must end; it may define a `let mut` or a `ref`. |
| Session file | `init.endo`, `.local-env.endo`, completers | Runs at a set moment. Definitions in the first two reach the prompt. |
| Script | any other file | Can be run, not imported. No exports. |

- Session files and scripts have a `uses` line for their top-level code; a module has none, so
  importing it can never do anything. A module's `let r = ref …` with a pure value is allowed like a top-level
  `let mut`: it runs once. Using it later has the effect `state`.
- A missing or incomplete `uses` line is an error that shows the whole line. When the prompt loads `init.endo` or a
  sourced file, it is a warning and the file runs, because a shell has to start. **(call)**
- In the completers folder, a PascalCase file is a module and every other file a completer. The command
  name comes from `Completion.register`, not from the file name.
- `source file` is prompt-only and lets the file's definitions reach the prompt. Files use `import`
  instead of `source` and `run_script`.

**Visibility.** A file sees only its own definitions, its imports and the standard library. It
never sees prompt definitions or files that happen to be loaded. Completers share code through
modules: `_ssh_hosts.endo` becomes `SshHosts.endo`, and `ssh`, `scp` and `ssh-copy-id` start with
`import SshHosts`. It reads `~/.ssh/config` through the `File` functions instead of running `grep`,
so its function needs `uses fs.read, env` (`env` for `HOME`).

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
  brace expansion work in bare words; a glob needs `fs.read` and `~` needs `env`. `$VAR`, `${…}`, `$(…)` and backticks
  are errors whose message names the replacement, such as `env "HOME"`. **(call)**
- **Printing or capturing.** `& cmd` as a statement, or as the last line of a function, prints to
  the terminal and yields `result<unit, Error>`. This keeps aliases such as
  `let ll ...args = & exa -l ...args` working, and `let passthrough` is no longer needed. In
  parentheses, or as the value of a `let` or an argument, it captures: `result<str, Error>`, or
  `result<T, Error>` if the last stage is a function returning `T`. Captured text loses one line break
  at its end, as today. Printing needs `console`, which `process` includes. **(call)**
- **A pipeline fails** if any stage fails. A stage that ends only because the next one stopped reading,
  as `git log` does before `head -n 5`, has not failed. The error is that of the last failing stage.
  **(call)**
- The last line of a branch or `match` arm that ends a function counts as the function's last line.
  **(call)**
- **Failure** of a printing statement propagates as with `?`: a function must return a `result`,
  and a script stops with the command's exit code. `try … with` handles it instead. **(call)**
- `> >> 2> &>` need `fs.write`, `<` needs `fs.read`. `2>&1` and the environment block
  `& { NAME = value } cmd` stay. A value there is a text, a truth value or a number, which becomes the text that
  `toText` gives, as for an argument `(expr)` and `let export`. Here-documents, process substitution, `&&`, `||`, `$?` and
  background jobs are prompt-only. **(call)**

**Built-ins.** `cd`, `rm`, `cp` and the other built-in commands are commands in files too, written with `&`. A typed
function exists only where the library declares one, such as `ls`, `ps` or `File.delete`. Either way they have their own
effects: deleting a file needs `uses fs.write`, not `uses process`. Structured output recognition of commands such as `docker ps` is prompt-only until
typed functions replace it. `exit n` is allowed only in a script's top-level code. **(call: the last
two sentences)**

**Which of today's features files keep. (call)** Whatever today's tests cover and this table does not list
stays as it is. `docs/language/` alone is no guide, since it also describes things that were never built.

| Today | In files |
|---|---|
| `let export X = …` | stays, in scripts and session files; needs `env` |
| `export X`, `let global` | removed; use `let export` or a module |
| Properties with `get` / `set` | stay; reading and writing count as calls, with their effects |
| Inline `module X =`, `open` | stay; if two opened modules share a name, using it bare is an error |
| Calling a unit function by its bare name | prompt-only; files write `f ()` |
| Command without `&` | prompt-only |
| `break`, `continue` | stay |
| `return` | removed; no `.endo` file in the repository uses it |
| `shape.radius` on a union | only if every case has that field; otherwise `match` |
| `x == y :: rest` | reads as `x == (y :: rest)`: `::` and `@` bind tighter than `==` and `<` |
| `(xs \|> map _.name)`, where `_` belongs to the parentheses | in parentheses that hold a pipe whose first value contains no `_`, an argument `_.name` of a stage is a function of its own: `(xs \|> map (fun x -> x.name))`. Everywhere else `_` belongs to the nearest parentheses or argument, as today: `each (print _.names)`, `filter (_.name \|> startsWith _.prefix)` |
| `"=" * 40` | replaced by the function `repeat` |
| A bare value such as `42` as a statement | prompt-only; in files an unused value is an error |
| `let f x = x?`, which wraps its result by itself | write the wrapping: `Ok (x?)` or `Some (x?)` |
| `string` as a type name | `str` |
| Size and time literals | stay; their arithmetic follows the `i64` rules |
| `let passthrough` | removed, see above |
| `"Hello, $name"` | an error; use `$"Hello, {name}"`, or `\$` for a dollar sign. Single quotes stay literal |
| `exec path args` | stays, as a function with `uses process` that returns a `result` |

### Number types

- Fixed size: `i8`, `i16`, `i32`, `i64`, `u8`, `u16`, `u32`, `u64`, `f32`, `f64`.
- Unlimited: `bigint`.
- `int` and `float` are removed. The error message suggests `i64` and `f64`.
- A literal takes the type expected at that spot: an annotation, a parameter, or the other operand, as in
  `x + 5` with `x: u8`. One that does not fit its type is a compile error. If there is
  none, a whole number is `i64` and a fractional one `f64`. Later uses do not count: after
  `let x = 5`, `x` is an `i64`, and passing it to a `u8` parameter is an error. Within one statement a
  number stays open until its end, so `5 |> double` works for a `double` that takes a `bigint`. **(call:
  the last two sentences)**
- An arithmetic operator whose operands stay undetermined, as in `let add x y = x + y`, uses `i64`.
  `+` on strings needs a type that is known to be `str`. **(call)**
- Conversions between number types are always explicit. Widening always succeeds; converting a whole
  number to `f32` or `f64` rounds. Narrowing needs a proof, or uses the
  `option`-returning form: `u8 x` and `tryU8 x`. **(call: the names)**
- `length` is for lists. For strings there are `byte_length`, `codepoint_length` and `grapheme_length`. All
  four return `i64` and guarantee `result >= 0`. Lists and strings are also shorter than `2^62`, counted in
  elements and bytes, so `length xs + 1` needs no extra bound; growing larger counts as running out of memory. **(call: the
  upper bound)** This is known for every value the running program has built. For one that appears only
  in a clause or as the argument of a lemma, it must be proven before it can be passed to a function,
  since such a list may be longer than any real one. For the same reason the port may not drop calls
  that build a list or string, even if the result is unused.
- Division rounds toward zero and `%` takes the sign of the left operand, as today and as in
  WebAssembly.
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
- `==` on a type that contains a function, `ref`, `lazy` or `seq` is an error. `<` and the like work on
  numbers, on `str` by its bytes, and on `Size`, `TimeSpan` and `DateTime`. Where a generic function
  compares its arguments, or puts them into a `ref`, its type variable carries that restriction and it is
  checked at each call. **(call)**
- A type that is still unknown at the end of a statement and is no number, as in `println []`, needs an
  annotation. **(call)**
- `try e with` whose body gives a `result` or `option` unwraps `Ok` and `Some`, and hands `Error` and `None`
  to the handler, as today.
- If a field is read from a value of unknown type, and exactly one record type that the file declares or
  imports has that field, that type is taken. Otherwise an annotation is needed. **(call)**
- `unreachable` is an expression of any type for places that cannot be reached, such as the `None`
  arm when a condition rules out `None`. That it cannot be reached must be proven. **(call)**
- Only functions and literals become generic by inference. `let r = ref []` has one element type, so
  it cannot be written as one type and read as another. **(call)**
- An unused `result` is an error; `ignore` discards one on purpose.
- Disposable values keep today's `let use` / `let manual` rule. One bound by a pattern, as in
  `| Ok fd -> …`, is closed at the end of the arm, unless the body gives it on in every path, as in
  `| Ok fd -> Ok fd`. Giving out what is closed is an error, also for code that runs later. `endo check` lists `let manual` next to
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
- Clauses are Endo `bool` expressions without effects. They may call only functions that are pure
  *in that call*, counting the effects of functions passed in, and are shown to end.
- If a clause mentions a function that contains an `assume` or anything unproven, directly or through
  its calls, the clause is kept as a runtime check even when it is itself proven. Otherwise the
  assumption would be used without ever being checked. **(call)**
- Integers inside clauses are exact and unlimited, whatever their type outside, and different
  integer types may be mixed. A clause checked at run time computes with `bigint` too. Passing such a value to a function that takes a fixed-size type
  must be proven in range. **(call: the last sentence)**
- "For all" and "there is" are today's list functions `forall` and `exists`, over lists and ranges. There
  is no other quantifier and no new syntax. They are defined by recursion like any other function, so the
  solver may need a lemma for them. **(call)**
- `forall p xs` and an element type with the condition `p` say the same thing, and the checker turns
  the first into the second where a list is passed or returned. **(call)**
- A call in the body to a pure function that ends means the same value as that call in a clause. So after
  `let n = length xs`, the checker knows that `n` is the length. **(call)**
- A clause must make sense by itself, where `a && b` lets `b` rely on `a`: `requires 10 / x > 2` is an error unless an earlier clause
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

type Vec<'a, 'n: bigint> = list<'a> where length self == 'n

let at (xs: list<'a>) (i: i64 where i >= 0 && i < length xs): 'a = xs[i]
let zipSame (xs: Vec<'a, 'n>) (ys: Vec<'b, 'n>): Vec<('a, 'b), 'n> = …
```

- **Conditions:** `T where cond` may appear wherever a type may. `self` names the value; for a
  parameter, its own name works too. Conditions follow the rules for clauses.
- **Dependence:** a parameter's type may mention earlier parameters, and a return type may mention all
  of them. A record's own `where` relates its fields, written with `self` as for any other type, as in
  `where self.low <= self.high`; field types cannot mention other fields.
  Conditions in types cannot read a `let mut` or a `ref`. **(call: the last two sentences)**
- **Value parameters:** types may take values, as `'n: bigint` does above. **(call: the details)**
  - They are written with a tick, like type variables, so a misspelt name cannot silently become a new
    parameter.
  - In each signature, one parameter must fix it through an equation such as `length self == 'n`, so
    that its value can be computed where a runtime check needs it. Other types may then use it, as in
    `type Index<'n: bigint> = i64 where self >= 0 && self < 'n`. It does not exist at run time otherwise.
  - A mismatch in a value is a duty to prove, not a type error. Plain types alone decide whether a
    program is well-typed.
  - Anything but a name or a number is put in parentheses: `Vec<'a, ('n + 'm)>`.
- **Type variables** such as `'a` may be used in function signatures, which is new.
- **Inline conditions** do not create a new type. An `i64 where …` can be used as an `i64`; the
  other direction needs a proof. A `where` on a parameter means the same as a `requires`.
- **Named types** with `where`, such as `Port`, are types of their own. `Port x` constructs with a
  proof and `tryPort x` returns an `option`. Going back needs nothing: a `Port` can be used as an
  `i64` and a `Vec` as a `list`, because that never loses a guarantee. The result of `p + 1` is an
  `i64`.
- **Containers:** a list, option, tuple, result or immutable record of a conditioned type can be used
  as one of the base type. A `ref` cannot, nor can any type that contains one, because someone could
  then write a value that breaks the condition. **(call)**
- **Inference and named types:** a value keeps the type `Port` when passed around. Where several types
  meet, as in `[p; 80]` or `max p 80`, the base type is used. **(call)**
- **Function types** may carry conditions and effects: `(i: i64 where i >= 0) -> str uses net`.
  Passing a function with a stricter condition than expected needs a proof. **(call)**
- **Lambdas over lists:** facts about elements live in the element type. `filter p` returns a list
  whose element type has the condition `p` (if `p` is pure), and `map`, `fold` and the like give the lambda's argument
  the element type. So `xs |> filter (_ != 0) |> map (fun x -> 100 / x)` is accepted. Functions that
  compute new values, such as `sum`, do not pass the condition on. **(call)**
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
  to end; `uses diverge` is not allowed on a lemma, and neither is passing it a function that has
  any effect.
- Arguments of a lemma follow the rules for clauses: pure, and shown to end.
- Calls to a lemma are removed from the running program, arguments included, only if the lemma and
  everything it calls are fully proven and contain no `assume`. A `requires` of the lemma that is not
  proven at the call stays as a runtime check. Otherwise the whole call stays.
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
- `process` implies every other effect except `state`, and so also `diverge`: a program outside can do anything and
  may never finish, but it cannot reach the refs and properties of this one. What runs a program and changes shared
  data declares `uses process, state`. It covers `diverge` only for what is called: a loop or recursion of one's own
  that is not shown to end needs `diverge` or a `decreases` also beside `process`. **(call)**
- `state` covers reading or writing a `ref` the function did not create itself, any top-level
  `let mut`, and shell properties such as the prompt preset. A `ref` that never leaves the function that
  created it is local, also when a lambda inside uses it. So is a script's top-level `let mut` that only
  its top-level code uses. What changes with each command, as `$?`, is `state` too. **(call)**
- Making a text of a `ref`, as `println r` does, reads it and has the effect `state`. A generic function that makes a
  text of a value of type `'a` cannot be given a type that holds a `ref` for it; that is found from its body, checked
  at each call, and written `'a: refFree` in a signature. **(call)**
- **Functions as arguments. (call)** A parameter such as `f: 'a -> 'b` without `uses` accepts any
  function. The effects of the function passed in are added at the call, without extra syntax; `map`
  works this way. In return, `f` may only be called, or passed on in the same way, also from a lambda
  that is itself only passed on. To store, return or keep `f`, its type must state its effects:
  `(f: unit -> unit uses net)`, or `uses none`. So the signature always shows which case applies. This is an error only
  where a type is written: in exported functions, fields and annotations. Private functions and those of scripts and
  session files may return or store `f`, and the effects are inferred. The body of a `lazy` or `seq` may call `f` in no
  file unless its type states its effects, since the type of a `lazy` or `seq` has no place for them.
- An exported value that holds functions with effects states them in its type.
- Everywhere except parameters, a function type without `uses` means pure. **(call)**
- **Variadic functions:** calling a known function `let f a ...rest` with its fixed arguments only passes an
  empty list; with fewer it is a partial application. If `...rest` is the only parameter, `f ()` passes the empty
  list, also if the elements are `unit`; `f (())` passes one `()`. If nothing tells the type of the elements of
  such an empty list, it is `unit`. As a function value it takes the list as its last argument. **(call)**
- **Partial application. (call)** `a -> b -> c` and `a -> (b -> c)` are the same type, and a function value
  remembers how many arguments its definition takes. So:
  - Giving a known function fewer arguments than its definition has runs nothing. The resulting
    function's type carries its effects and those of any functions already supplied: `map f` prints if
    `f` does.
  - Calling a function value counts all effects in its type, even with fewer arguments, because it may be
    a function that runs after the first one and returns another.
- **Callbacks:** registering one, as `Completion.register` does, requires the registering code to
  declare the callback's effects. **(call)**
- **`lazy` and `seq`** bodies must be pure. A `lazy` body must end. A `seq` may be endless, and a
  recursive call inside its body needs no measure, so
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
- A measure is an integer expression that must be proven to be at least 0 and to shrink, a list or union
  value of which only a part is passed on, or a tuple of these where the first that changes must shrink.
  **(call)**
- Mutual recursion needs a `decreases` on each function, over the same measure. **(call)**
- Inside its own body, a recursive function used as a value counts as a function that may only be given
  arguments with a smaller measure. In `items |> map depth`, the elements are parts of `items`, so
  recursion over trees works. **(call)**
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
  that could have the same type, including those of generic type, except the value just written.
- A function that returns a new `ref`, or anything containing one, is not pure: it has the effect
  `state`. Two equal calls give two different cells. The top-level code of a module runs once, so it may make one.
- After any call with the effect `state`, nothing is known about any `ref` or top-level `let mut`.
- A `ref` or top-level `let mut` cannot hold a function, or a type containing one. Otherwise a
  function could call itself through it without counting as recursive.

### When a program stops

A failed runtime check ends the running script or the current prompt command, never the shell. A
failing completer offers no completions. `try … with` cannot catch it. **(call)**

`let use` cleanup and `finally` run after a failed check, after `exit`, and after Ctrl-C. They do not
run when memory or stack runs out or the process is killed; open files are then closed by the runtime
or the system. The Isoline port implements the first group with WebAssembly exceptions, since a trap
skips cleanup; for Ctrl-C, the running program checks a flag and throws. **(call)**

- A `finally` block may run at any point of its `try`. It is therefore checked knowing only what held
  before the `try`, and nothing about any `let mut` or `ref` written inside it.
- An error during cleanup never replaces the failed check, `exit` or Ctrl-C that is under way; it is
  printed. Ctrl-C during cleanup prints a warning, and the next one abandons cleanup.
- Defining a name again at the prompt affects later commands only. Functions already defined keep the old
  definition, against which they were checked.

**(call: all three)**

### New syntax

New: `uses`, `requires`, `ensures`, `decreases`, `invariant`, `assert`, `assume … because`, `where`
on types, `type X = T` aliases with a condition, value parameters on types, `'a` in signatures,
`uses` in function types, `unreachable`, `xs[i]`, `(expr)` as a command argument or stage, `args`, and
the number type names. The new words are reserved only in the positions described above. **(call)**

## `endo check`

A new command that checks files without running them, and replaces today's `endo --check` flag at the
switch. It prints errors, then a report of every `assume`, `let manual`, float check, and
declared or inferred `process` or `diverge`. `--forbid assume` turns the first into an error, for use in CI. The report includes imported files, `.endoi` files mark contracts that rest on an
`assume`, and `--json` gives output for tools and agents.
Until verification lands, it also counts the duties not yet proven, says that nothing was verified,
and succeeds if there are no other errors. Afterwards it fails on anything unproven. A project file for such settings
is designed with verification, which needs one to pin the solver. **(call: the details)**

## The typed tree

The checker's result, and the agreed input for the Isoline port and the verifier. It is a new component,
written from scratch and free of CoreVM types. Today's inference pre-pass ignores most errors, skips
loops and shell statements, and only reports types per function, so it cannot be tightened into this. It
stays as it is for today's pipeline.

**The first task of plan 1.1 is an interface document for the tree, agreed with the port session.** The
starting point, including what that session asked for: **(call)**

- **Level:** desugared. `?`, `?.`, comprehensions, pipes, placeholders and computation blocks are gone;
  `match`, loops, `lazy` and `seq` remain.
- **Names** are resolved to a local, parameter, top-level binding, import or built-in.
- **Types:** one for every expression, with number sizes. Types can contain expressions, so level 2 can be
  added later.
- **Functions** state how many parameters their definition has. A direct call gives exactly that many;
  partial application and applying a result to further arguments are nodes of their own. A call through a
  function value lists its arguments, and generated code compares the counts. Tail calls are marked. Each lambda and nested function lists what
  it captures.
- **Generics** stay generic. Each call lists its type arguments, and the port decides whether to
  specialise.
- **Early exit:** `?` and failing command statements become a node that leaves the function, passing
  through the cleanup of the scopes in between.
- **Cleanup:** each scope lists what `let use` closes; `finally` is a node.
- **Top-level bindings** say whether they are mutable and whether they outlive a prompt command.
- **One tree per file**, referring to imports by module and name.
- **Contracts, effects, invariants and measures** as written or inferred. Until they are checked, each
  function lists the clauses that are missing from the tree, and the port refuses to compile it.
- **Source locations** throughout.
- **Meaning**, not only shape: evaluation order, and how values are printed.
- **Commands** (from 1.2) and prompt-only constructs (stage 4) are added as new nodes.
- **A text form** that can be written by hand and is validated when read, so the port can write tests
  before the checker exists.

**Proof marks.** Each place that needs a proof has a mark with a number that is unique in its file. Whether
it is proven is kept in a separate table, because the checker does not know. A mark is *open*, *proven*,
or *proven but keep the check*, for clauses that rest on something unproven. The port emits a runtime check
for all but the second, and a failure names its file, mark and location. The closed list of kinds:

| From | Marks |
|---|---|
| 1.1 | integer overflow, division by zero, index, narrowing, shift amount, negative exponent, `unreachable` |
| 1.3 | `requires` at a call, `ensures`, type condition, value parameter mismatch, stricter function argument, `invariant`, `assert`, measure, `assume` (never proven), clause that makes no sense by itself |

**The built-in catalogue** lists every built-in the checker accepts, and the port implements exactly that:
names and plain types in 1.1, commands and effects in 1.2, contracts in 1.3. An entry can be marked as
working for any integer type; each call then names the type it uses.

**Library functions such as `map` and `length` are written in Endo**, and that source is their only
definition: the catalogue entry, the contract and the solver's view come from it, and the contract is
proven instead of trusted. The solver needs a simple recursive definition. Where a faster one is wanted, the
library has both, and the fast one's `ensures` says that it equals the simple one. This project owns
signatures, contracts and simple definitions; the port owns fast versions, WebAssembly text and functions
that reach the system. Until verification exists, these contracts are not shown as proven. **(call)**

Later changes to the tree or the catalogue go through pull requests of their own that both sessions agree
to.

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
- Results are saved, keyed by obligation, solver identity and limits. They live in the
  user's cache folder and are never read from a project. Someone who can edit them can fake a proof, so CI runs `endo check --fresh`, which ignores them. **(call)**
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
  needs a hard time limit. Reaching it counts as `Unknown`, is reported as a time limit, and is not
  saved, because it depends on the machine.
- A quantified fact about all elements of a list worked for simple cases, but one later probe gave
  "unknown" for wrong code. This is why facts about elements live in the element type.
- **Contradictory conditions prove anything.** `requires n > 5 && n < 3` made every claim in the
  function hold. `endo check` therefore reports a `requires`, type condition or `assume` that can never
  be true as an error, looking at all conditions of a function together. If the solver cannot tell, that is a warning. **(call)**
- Plain accumulators, as in `factorial` and `fib` in `examples/recursion.endo`, do need a bound or a
  `checked…` operation, as expected.

- A long list needed as a counterexample, such as one of 1,000 elements, also gives "unknown".

Not tried: strings, floats, unions, generic lists, function arguments with conditions, and questions as
large as real functions produce.

## Stages

Separate projects, each with its own plan.

0. **Solver trial.** Done, see above. To be extended before plan 1.3 with element types, unions, strings
   and larger functions.
1. **Strict front end (this project)**, as three plans:
   1. The tree's interface document, then the tree with its text form, merged first and on their own;
      then parser, plain types, number sizes and their proof marks, exhaustiveness, visibility,
      `endo check`, a checker-only mode in endo-test, and the plain-type catalogue. The parser reads the
      whole strict grammar from the start. What 1.1 does not check yet (effects, commands, contracts,
      `where`) is kept in the tree and reported as "not checked yet". Named types with `where` are a layer
      over plain types, so 1.1 infers with plain types only.
   2. Effects, commands and pipelines, and the built-in catalogue. Also the rule that recursion ends: every
      recursive function and every `while` loop has a measure, found or written, or `uses diverge`. A measure that
      only a proof can confirm is accepted without a check until plan 1.3, which adds the check at run time;
      `endo check` names each one with its place. So until then such a program may run forever without `uses diverge`. A
      written `decreases` that names nothing which the call or the loop changes is an error.
   3. Contracts, dependent types, lemmas and proof marks; the formatter; new documentation. Not needed for the
      switch. Until then a file with such clauses is an error, `not supported yet`, never silently accepted. `decreases`
      belongs to plan 1.2.
2. **Isoline port (parallel session, own design).** Generates code from the typed tree, implements the
   catalogue, and emits a runtime check for each unproven place.
3. **Verification.** The verifier, the solver interface and Z3. It needs only stage 1, and comes after the
   switch (decided by the owner on 2026-12-23, so that both projects reach the main branch sooner).
4. **The switch.** Needs stages 1.1 and 2, and the commands of 1.2. The checks of effects and endings may follow it. Places that need a proof are checked at run time, except for measures, see 1.2. A front end that turns prompt input into the typed
   tree; the converter; conversion of tests, completers and examples; LSP support. Then the old
   pipeline goes away. This belongs to this project, not to the port.

**The first implementation plan covers 1.1 only.** Every recursive function and loop needs a measure,
found or written, or `uses diverge` as soon as 1.2 is done.

Until the switch:

- Existing scripts run exactly as today, on CoreVM.
- Code in the new syntax can be checked but **not run**. Today's parser reports a syntax error for it.
- `endo -o program.wasm` stays as it is; it is switched off or replaced as part of the port.

The full promise, "cannot crash", holds for a file that `endo check` accepts once verification is done. Between
the switch and then, a place without a proof stops the program with a message when its check fails.

### Migration

- About 1,880 `.endo` files exist, about 1,850 of them under `tests/`. They are converted once, at the
  switch. Contracts are added later, where they are useful; that needs no second conversion. Tests of prompt
  syntax move to a test mode that runs prompt input. A converter does the mechanical part. **(call)**
- Stage 1 delivers its own tests as `.endo` files in a folder of their own, and converts the
  completers, the examples and a selection of the existing language tests there. They show whether the
  language is usable, and give the port something to test against long before the switch. CI's formatting check skips
  that folder until the formatter knows the new syntax. **(call)**
- New documentation pages are marked as not yet runnable and excluded from `check-doc-snippets`. They
  replace the current pages at the switch. **(call)**

## Left to the builder

The strict parser and its syntax tree are new and free of CoreVM types. The existing ones hold CoreVM
types, and new node kinds in the existing tree would force changes to the code generator, which is off
limits. The lexer may be shared. A CMake target of its own, which does not link CoreVM, enforces this. **(call)**
Beyond that:

- The data structures of the typed tree and the representation of effects.
- The exhaustiveness algorithm and error wording.
- How stage 1 is split into reviewable pull requests. The main branch must stay green throughout.
