# Ownership, threads and memory in Endo

Status: proposed, waits for the owner's approval · 2026-12-24

This extends the [approved design](2026-12-22-strict-verified-language-design.md) ("the spec") and
[plan 1.2](../plans/2026-12-24-strict-effects-1-2.md) (its decisions are D1 to D19). **Decided** marks what the owner
decided on 24 December. All else is a proposal. Names of library functions that do not exist yet are examples.

## Intent

Endo stays the language of the shell and of ordinary programs, and becomes one for servers, drivers and number
crunching too: memory that is freed at a known point, values with one owner, threads without data races or deadlocks,
floats that are always numbers. It is one language with three levels of memory, not three dialects.

## Goals

- Scripts and typed lines look as they do today. Nobody meets ownership who does not ask for it.
- A program that does not say `gc` never runs a collector. **Decided.**
- No use after closing, no double closing, no forgotten closing, no change behind somebody's back: at compile time.
- No data race can be written. A circle of threads that wait for each other is refused, or stops with a message.
- What cannot be shown stays a check at run time, also in native code. **Decided.**
- Everything that is trusted can be listed.

## Non-goals

- To match Rust in what can be expressed without copying. The table under level 2 says what is missing.
- Threads that outlive the call that started them; `async`; weak references; real-time guarantees.
- To prove the checker, the compiler, the allocator or Isoline correct.

## The three levels

| | 1: values (default) | 2: `own` | 3: `gc` |
|---|---|---|---|
| For | nearly everything | buffers, connections, transactions, device registers | graphs whose parts point at each other |
| Users of one value | any number | one owner, who may lend it | any number |
| Can change | no, except a `ref` | yes, by the owner or who it is lent to for changing | through a `ref` |
| Freed | when the last user is done | when the owner is done | some time later, by a collector |
| Written | nothing | `own` at the type, `own` and `change` at parameters | `gc` at the type |
| May cross to another thread | yes, without a `ref` in it | yes | no |

<!-- endo-no-check -->
```endo
type Person = { name: str; age: i64 }                         // level 1: as today

own type Connection closed by Connection.close =              // level 2: exactly one owner
    { socket: Socket; pending: Buffer<u8> }

gc type Node = { name: str; next: ref<option<Node>> }         // level 3: can point back at itself
```

## Level 1: values that are counted

Each object has a count of its users. The compiler inserts the counting, and leaves out most of it: a function that
only looks at a value does not count, and a value that is used for the last time is handed on. If the count is 1, `map`
or `{ p with age = 31 }` may reuse the memory in place, which nobody can observe. This is the method of Koka (Perceus)
and Lean 4.

### Is it true that level 1 has no cycles?

An immutable value can only hold values that existed before it, so it cannot reach itself. Each exception was
looked at:

| Value | Can it reach itself? |
|---|---|
| number, `str`, list, tuple, record, union, option, result, also recursive types | no |
| function, partial application | no: what it holds is older. **One duty for the compiler:** a local `let rec f … and g …` holds itself today. Instead, the group shares one object with what it captures from *outside*, and a function finds itself through that |
| `lazy` | no. It changes once, from its body to its value, but the value is made only of what the body holds, and that is older. `let rec` is only for functions |
| `seq` | no; it remembers nothing |
| `let mut` at the top level | no. It is a root, not an object |
| `ref` | **yes**, it is the only thing that changes after it was made |

So a cycle needs a `ref` whose content reaches that same `ref`. The type shows this, on one condition: that a type cannot
hide a `ref`. Functions do hide what they hold:

<!-- endo-no-check -->
```endo
let r: ref<option<lazy<i64>>> = ref None
let hidden = lazy (snd (r, 1))      // holds r; its type is only lazy<i64>
r <- Some hidden                    // r -> hidden -> r, and no type is recursive
```

Two rules close this. The first exists; the second is new and also carries the threads below.

1. A `ref` cannot hold a function, or a type that contains one (the spec).
2. **Holding counts as using.** A function, `lazy` or `seq` *holds* the outer names in its body and the arguments it was
   already given. If the type of one of these contains a `ref`, or a function with `state`, then the function has `state`
   too, even if it only passes the value along. A `lazy` or `seq` has to be pure, so there it is an error.

A detour through a generic function must not lose this: `let hide x = lazy (snd (x, 1))` has the type `'a -> lazy<i64>`,
and `hide r` would hide `r` again. So at a call whose `'a` contains a `ref`, each function *written in the result type* of
the signature, or in a parameter lent for changing, gets `state`, and a `lazy` or `seq` written there is an error. A
function that comes out *as* an `'a`, as
from `fst`, is one that the caller had before, so nothing changes. A `ref` that stays local (D9) keeps its exception.

### The rule for the mark

**A type needs `gc` if a value of it can hold a `ref` whose content can hold a value of the type again.** The checker
walks the declarations: fields, cases, type arguments, contents of `ref`. For a generic type it notes which parameters
stand under a `ref`. All declared types on such a circle need the mark; the fix is one word.

<!-- endo-no-check -->
```endo
type Tree = { label: ref<str>; children: list<Tree> }    // no mark: a `ref<str>` leads nowhere
type Node = { name: str; next: ref<option<Node>> }
// error: a 'Node' can reach itself through 'next', so counting alone would never free it
//   fix: write 'gc type Node', or refer to other nodes by a number or a name
```

`gc` on a type that needs none is an error too, so that the mark always means something.

**Today's `ref`** stays: a counted cell. `Account = { owner: str; balance: ref<i64> }` needs no mark. No `.endo` file of
the repository declares a type that does (searched for `ref<`; there is one such declaration, `Account`).

### What it costs

- Time: counting, most of it removed, and a branch that asks whether a value is shared between threads. The Koka
  paper reports one tree benchmark within 10 % of C++'s `std::map`, and more than a factor of 2 between their optimised
  and plain counting on it. The optimisations are therefore not optional, and those numbers are not ours.
- Freeing a long list takes time in proportion to its length, at the point where its last user is done. "Known point"
  does not mean "short". It has to work without recursion, or a list of a million elements overflows the stack.
- Space: on Isoline, an element of a `list<i64>` takes 40 bytes today (a cell of 24, a box of 16; computed from the
  layouts). With 4-byte pointers and typed cells it would be 24. A copying collector also needs room for a second
  copy, and counting does not.
- A value lives as long as it is reachable, not as long as it is useful. A forgotten entry in a list is still a leak.

## Level 2: values with one owner

### Which model

| | Lending that ends with the call (Hylo's direction) | Lifetimes (Rust) |
|---|---|---|
| A lent value can be | passed on, matched, used in a lambda that is only called | also stored, returned, kept in a type |
| Lifetimes to write | never | sometimes, and in types |
| To the prover, a change is | value in, value out | needs a model of later writes through a returned reference |
| Cannot express | returning a place inside a buffer; an iterator that holds its buffer; a parser type that holds a slice; a lock guard as a value | graphs without indices, among others |
| Size of the checker | one pass over each function | flow of loans through all types |

**Recommended: lending that ends with the call.** It is sound with four short rules, never needs a lifetime, and fits
contracts: `f (change x)` means "`x` becomes a new value", so Z3 needs no model of memory. It costs less here than in
Hylo, because most of what one wants to return out of a buffer is level 1 and is simply counted:
`Buffer<str>` gives out a `str` without copying it. What is lost is returning a *place*. Return an index, or pass a
function that gets the place. A parser that keeps a slice of its input keeps the input as `str` and a position.

### The four rules

1. **One owner.** An owned value belongs to one name, one field or one element.
2. **Lending ends with the call.** A lent value can be read, matched and passed on. It cannot be stored, returned, or
   held by anything that lives longer.
3. **Many readers or one changer.** While a value is lent for changing, nobody else can use it or a part of it. While it
   is lent for reading, nobody can change it.
4. **Handed over is gone.** The old name cannot be used afterwards, on any path.

<!-- endo-no-check -->
```endo
let total (numbers: Buffer<i64>): option<i64> = …                  // lent for reading: nothing to write
let append (numbers: change Buffer<i64>) (n: i64): unit = …        // lent for changing
let send (connection: own Connection) (text: str): result<unit, Error>   // handed over: it is closed in here
    uses net = …

let mut numbers = Buffer.make ()
append (change numbers) 5          // `change` is visible at the call, too
println (total numbers)
```

- What is written: `own` and `change` at a parameter, `change` at the call. What is inferred: everything else. If a word
  is missing, the error has the line to paste. Only a `let mut` or a `change` parameter can be lent for changing.
- `change` works for every type, also `change i64`. It replaces many uses of `ref`: nothing is shared.
- `n <- n + 1` writes a `change` parameter. In `ensures`, `old n` is its value before the call (plan 1.3).
- A path names a part: `change c.pending`, `change rows[i]`. Two different fields may be lent for changing at once, two
  elements may not, since `i == j` is possible: `Buffer.swap (change rows) i j`.
- A `match` lends its value to the arms. If an arm gives a part on, the `match` takes the value apart, and its name is
  gone afterwards. For a new value nothing changes: the arm finishes what it takes out, as in the spec.

### Finishing

The spec's `let use` and 1.2's analysis (D14, D19) become this level; there is no second notion. `closed by f` moves
from the library's catalogue into the language.

- An owned type without `closed by` holds only memory. It is freed at the end of its owner, without a word.
- A type `closed by f` is finished by `f`, or by handing it over. `let use x` calls `f` at the end of the block if `x` is
  still there, also after a failed check or Ctrl-C. A plain `let x` has to be finished on every path, and
  the checker proves that. So `let manual` loses its purpose, and goes.
- Several functions may finish a value. `Transaction` is `closed by Transaction.rollback`, and
  `commit (t: own Transaction)` takes it over: who forgets to decide rolls back.
- All ways that meet again must agree whether a value is still there, as in 1.2. Loops too: a value from outside cannot
  be handed over in a loop body.
- Only the file that declares a type with `closed by` may take it apart. Otherwise a pattern could dissolve a
  connection without closing it.
- A `finally` block can only use owned values that its `try` does not hand over.

### Lambdas

The spec has the needed notion already. A parameter `f: 'a -> 'b` *without* `uses` may only be called or passed on in the
same way. So a lambda that is given directly to such a parameter cannot outlive the call, and **may use owned and lent
names and `let mut`**, for reading or changing. Every other lambda, `lazy`, `seq` and partial application may not.

<!-- endo-no-check -->
```endo
let mut long = Buffer.make ()
lines |> each (fun line -> if byte_length line > 80 then append (change long) line)      // fine
```

- One that changes an outer name counts as lending that name for changing during the whole call (rule 3).
- **One that changes an outer name cannot have a parameter that contains a function, `lazy` or `seq`.** Through it, the
  lambda could be entered again in the middle of its change. Swift has a rule for the same hole (SE-0176).
- A type variable is not such a parameter: `id (fun () -> total numbers)` is refused, since `id` returns it.
- A local function that uses an owned name follows the same rules, and naming it counts as using what it uses.
- Two gaps in "may only be called": a private function without a written type may keep `f`, so there the checker has to
  find out. And `Completion.register` keeps its function although its parameter has no `uses` (D8); such functions of
  the library need a mark.
- A lambda that changes an outer name is not pure: it cannot stand in a contract, and after the call nothing is known
  about that name.
- An owned value at the top level can only be used by top-level code. Functions take it as a parameter. Otherwise a
  callback could change what its caller has lent. For an open file, this is new (E4).

### Generic functions and containers

- An option, result, tuple, list or generic record that contains an owned value is owned itself. A record or union that
  is *declared* with an owned field has to say `own type`.
- A type variable stands for levels 1 and 3 only, because a body may use an `'a` twice or drop it. A function that
  treats it as owned writes `own`, and is checked that way: `let id (x: own 'a): 'a = x`. The library does so for
  constructors, `|>`, `Option.map`, `Result.map` and `Buffer`, not for `filter` or `sort`.
- A `ref`, `lazy`, `seq` or `gc` type cannot hold an owned value: its users share it, or nobody knows when it ends.

### What is refused, and why

<!-- endo-no-check -->
```endo
// 1. A buffer that moves while somebody walks through it.
Buffer.each rows (fun row -> append (change rows) row)
// error: 'rows' is lent for reading until 'Buffer.each' ends

// 2. The same, hidden: the lambda enters itself through `again`.
let twist (f: (unit -> unit) -> unit): unit = f (fun () -> f ignore)
twist (fun again -> Buffer.update (change rows) 0 (fun row -> again ()))
// error: a function that changes 'rows' cannot be given a function

// 3. A place that outlives its buffer.
let first (rows: Buffer<Connection>): Connection = rows[0]
// error: 'rows' is only lent, so a part of it cannot be given out

// 4. Breaking a type's condition through a wider name.
let bump (n: change i64): unit = n <- n + 1
let mut port = Port 65535
bump (change port)
// error: 'change' needs exactly the type i64, and this is a Port

// 5. Finishing twice, on one of two ways.
let use t = Transaction.start database
if isGood then Transaction.commit t
Transaction.log t
// error: 't' may be handed over here already
```

## Level 3: `gc`

A `gc` type is used like any other. Its values are counted too, and a collector finds the circles that counting leaves
behind. It runs only when a value of a `gc` type is *made*, never in between.

**The promise not to use it** is an effect: making a value of a `gc` type has the effect `gc`. An exported function or
a script without `gc` in its `uses` line therefore never runs the collector, by the rules of 1.2 and without a new mark.
`process` must not imply `gc`, nor `threads` and `shared` below: a started program cannot run *our* collector. The
effect does not make a function impure for contracts; changing a `ref` does, through `state`.

### Which collector

The starting point was Isoline's. Its documentation shows a problem: WebAssembly's collected objects have no
finalizers ("the standard has none"), and linear memory cannot hold a reference to one.

| | Isoline's collector for `gc` types | A collector of our own for `gc` types, in linear memory |
|---|---|---|
| A `Node` with a `str` in it | when the `Node` dies, nobody lowers the count of the `str`: a leak, or every text is copied | works |
| A `list<Node>` | needs a second kind of list, and all generic code twice | works |
| Finding what is in use | exact, by the engine | not needed: it takes counts away along the edges and looks at what reaches zero ("trial deletion", Bacon and Rajan) |
| Speed for programs full of circles | better | worse, by how much is not known |
| Native code | needs the collector there too | the same code |

**Recommended: our own.** It is small, because each type needs a function "visit the parts" for freeing anyway, and it
looks only at objects that can lie on a circle: one bit in the header, set when a `gc` value is made, and passed on to
whatever holds such an object. The language does not depend on this choice, except that with Isoline's collector a `gc`
type could hold neither texts nor lists without a copy. Open question 1.

## How the levels meet

| Holder → content | Level 1 | `own` | `gc` |
|---|---|---|---|
| Level 1 (list, record, …) | counted | the holder is owned itself; a declared type must say so | counted; the holder can now be on a circle |
| `ref`, `lazy`, `seq` | counted; no function in a `ref` | error | `ref`: fine; the others: error, since a `gc` value holds a `ref` |
| `own` (record, `Buffer`) | counted; released with the owner | belongs to it, finished with it, last field first | counted |
| `gc` | counted | error: nobody knows when it ends | the normal case |

A `match` on level 1 or `gc` gives counted names that can be kept. On an owned name it lends the parts, unless an arm
gives one on. On a new owned value the arm is the owner.

## Threads

### Starting and waiting

**Recommended: calls that start threads and return when all have ended.** There is no thread that outlives its call, and
at first no handle for one:

<!-- endo-no-check -->
```endo
uses console, fs.read, net, threads, shared 0, diverge

let sizes = files |> Thread.map (fun path -> File.readAll path |> Result.map byte_length)

let (users, orders) = Thread.both (fun () -> loadUsers ()) (fun () -> loadOrders ())

let served = Lock.make 0
Thread.serve 8 (fun () -> accept listener) (fun (connection: own Connection) ->
    answer connection
    Lock.change served (fun n -> n <- n + 1))
```

- `Thread.serve count next handle` calls `next` in the calling thread until it gives `None`, and hands each value to
  one of `count` threads. This is what a server needs.
- Since the call waits, the borrow rules need no addition: a thread may *read* what the caller owns, such as a large
  table, as any lambda may.
- What this cannot say: start something here and await it in another function. `Thread.scope` with handles can follow.
  It needs one more rule: what a thread borrows stays lent until the *scope* ends, not until `start` returns.
- Results come back in the order of the input, whatever the order of the work.
- Starting threads has the effect `threads`. Background jobs at the prompt are processes, and have nothing to do with it.

### What may cross

A type variable or function parameter in a signature can have the limit `crosses`, beside today's `comparable`:
`map<'a: crosses, 'b: crosses> : (f: 'a -> 'b crosses) -> list<'a> -> list<'b> uses threads`. For a user's own
function it is inferred, and written if the function is exported.

| Value | Crosses? |
|---|---|
| Level 1 without a `ref` | yes, shared without a copy |
| `ref`, `gc`, and whatever contains one | no; the hint names `Lock`, or a copy of its content |
| A function | yes, if its type has no `state`. "Holding counts as using" makes this visible |
| `lazy`, `seq` | yes. Two threads may compute a `lazy` at once; the first result stays. The body is pure, so nobody can tell |
| Owned | handed over: yes. Lent for reading: yes, if its parts cross. Lent for changing: no |
| `FileHandle` and other handles of the system | handed over only: reading moves a position that the type does not show |
| `Lock`, `Atomic` | yes, that is their purpose |

**Why no data race can be written.** Two threads can reach the same memory only through immutable values, through owned
values that are lent for reading (which nobody can change meanwhile), or through a `Lock` or `Atomic`. A thread's function
cannot have `state`, so it reaches no outer `ref`, top-level `let mut` or property of the shell; a `ref` that it makes
itself is fine. A local `ref` of the function around it counts as `state` here.

For this, **`process` must stop implying `state`** (the spec, D7). Otherwise a function that says `uses process` could
hide a changed `ref`, and `files |> Thread.map (fun file -> & convert (file))` would have to be refused. A started
program cannot reach our memory, so nothing true is lost.

<!-- endo-no-check -->
```endo
let count = ref 0
files |> Thread.each (fun file -> count <- count.value + 1)
// error: 'count' is a ref, and a thread cannot use one from outside
//   fix: use 'Lock.make 0', or give the numbers back with Thread.map and add them
```

Two traps are in the runtime rather than in the types. Both have to be tests:

- **Counts.** Before a value crosses, it and all it holds are marked as shared, and from then on counted with atomic
  operations. Lean and Koka do this. It takes time in proportion to the value, once. It is needed for lending too: a
  thread that takes a `str` out of a lent `Buffer<str>` changes the count of that `str`. A `Buffer<f64>` has nothing
  to mark.
- **Later additions.** Whatever is put into a `Lock` must be marked at that moment. Otherwise an unmarked value becomes
  reachable from two threads that count it without atomic operations.

`Atomic` exists for whole numbers and `bool`, with sequentially consistent operations only. Weaker orders are a source
of mistakes that no rule here finds.

### A mistake in a thread

- An `Error` is a value: `Thread.map` gives a `list<result<…>>`, and an unused `result` is an error already.
- A failed check stops the program, as everywhere (the spec). The other threads are told to stop, as by Ctrl-C, their
  cleanup runs, and the message names the place. So one failed check in a handler ends a server.
- `Lock.change` that is stopped in the middle leaves the lock *broken*: nobody sees half a change. Whoever wants it
  then, which can only be cleanup code, gets an error that is printed, as for other errors in cleanup.

### Locks, and no circle of waiting threads

A `Lock` can only be used through a function that gets its content: `Lock.read`, `Lock.change`. There is no guard to
forget. Its content cannot contain a function, `lazy`, `seq` or a `ref`, nor, by the rule for `gc`, lead back to the same
lock: with a function in it, a circle could hide, and `gc` does not cross. An owned value in a lock is finished when its
last user is gone.

**Levels.** A lock has a number, its level, which is 0 if nothing is said. Who holds a lock can only take one with a
*higher* level. Functions say what they take: `uses shared 10` means "takes locks, none below 10", `uses shared` only
touches atomics. This is D18's limit beside an effect, inferred and proposed by `--fix` like the others.

<!-- endo-no-check -->
```endo
let stock = Lock.at 10 emptyStock           // : Lock<Stock, 10>
let journal = Lock.at 20 emptyJournal

let sell (item: str): unit
    uses shared 10
  = Lock.change stock (fun s ->
        remove (change s) item
        Lock.change journal (fun j -> append (change j) item))      // 20 > 10: fine

Lock.read journal (fun j -> sell (last j))
// error: 'sell' takes locks from level 10, and 'journal' with level 20 is held here

Lock.change stock (fun a -> Lock.change stock (fun b -> …))
// error: level 10 is not above 10. The same lock twice would wait for itself
```

While a lock is held, three things are refused: `threads`, `diverge` (and so `process`), and calling a function whose
effects are not stated. The second also keeps an endless loop from blocking everybody.

**Why this is enough.** Suppose some threads wait in a circle. A thread waits for the threads that it started, or for a
lock. Whoever waits for its threads holds no lock, so only the thread that started *it* can wait for it, and that one
holds no lock either; going on like this leads up the tree of calls and never back. So all wait for locks, each for a
higher level than it holds, and that is no circle. One duty for the runtime: if all workers are busy, a thread that
waits for its own runs them itself, or nested calls would wait for workers that never come.

| Shown by the checker alone | Needs Z3 (stage 3 of the spec) |
|---|---|
| Levels that are written as numbers. All of the example above | Levels that are computed, such as a lock per account with its number |

Until there is a proof, a computed level is compared at run time: each thread knows its highest one, and the program
stops with a message instead of hanging. For the usual case, two locks of one level, `Lock.changeBoth a b f`
takes them in a fixed order. That `a` and `b` are different locks is a duty like an index in range.

**What is not covered:** waiting for something outside, such as a socket, a pipe, a process, a file lock or a person.
Two threads that talk through a socket can still wait for each other. Channels are left out at first; receiving from
one will have the effect `diverge`, since nothing shows that a sender comes. A thread may also wait very long for a lock
that others keep taking. Someone at the prompt sees nothing of all this, not even a word.

## Floats without not-a-number

**`f64` and `f32` never hold not-a-number. Infinity stays a value**, so that an overflow is no new way to fail. The type
promises this, not the operator: every function of the library that gives an `f64` keeps to it, also `sum`.

| Operation | Can give not-a-number |
|---|---|
| `a + b`, `a - b` | infinity minus infinity |
| `a * b` | 0 times infinity |
| `a / b` | 0 / 0, infinity / infinity. `1.0 / 0.0` is `inf` |
| `a % b` | `b` is 0, or `a` is infinite |
| roots, logarithms, `**`, sine and the like | outside of their domain |
| negation, `abs`, `min`, `max`, comparison, rounding, from a whole number | never |
| `x + c`, `x * c`, `x / c` with a finite literal `c`, not 0 for `*` and `/` | never; the checker knows this alone |

- Each other operation is a duty to prove, with a mark in the tree like integer overflow. Until it is proven, the
  program checks the result and stops with the place. That is one comparison. Since not-a-number passes through
  `+ - * /`, one check at the end of an expression is enough.
- **The raw types are `ieee64` and `ieee32`.** Their arithmetic never stops and can give not-a-number. `f64 x` converts
  with a check, `tryF64 x` gives an `option`. Loops over large buffers compute in `ieee64` and convert once at the end,
  because a check in each step keeps a compiler from using vector instructions.
- `==` and `<` on `f64` are now a real equality and order, so `sort`, `max` and `distinct` need no special case. An
  `ieee64` can be compared directly, by the rules of IEEE 754, but is not `comparable` or `ordered` for generic code.
- **A trap for the prover:** `0.0 == -0.0` is true, but `1.0 / 0.0` and `1.0 / -0.0` differ. So `a == b` on floats, or on
  anything that contains them, must not become "a and b are the same" in Z3.
- `parseF64 "nan"` gives an `Error`; `inf` stays. Bytes from files are read as `ieee64`, and so are results of C
  functions.

## Raw memory

Endo needs it for device registers and C functions, but not before there is native code: inside of WebAssembly there
is no address to reach. Then, in modules only:

<!-- endo-no-check -->
```endo
let readStatus (device: Uart): u32 =
    unsafe because "Uart is only made from the board's address table"
        Raw.readVolatile<u32> (device.base + 0x18)
```

- `unsafe because "…"` is an expression, the counterpart of `assume … because`. `Raw.…` and functions declared
  `extern` work only in it. It switches off nothing else: types, ownership and effects are checked in there too.
- `endo check` lists each one with its reason, also in imported files; `--forbid unsafe` makes them errors; `.endoi`
  marks contracts that rest on one. The effects of an `extern` function are written by hand, believed, and listed.
- Unlike a wrong `assume`, a wrong `unsafe` is not caught when it runs, and can break any value of the program. This is
  the first thing in Endo of which that is true. It weakens the spec's "`assume` is the only way round a proof".

## What the runtime needs

**ASSUMPTION, to be confirmed by the engine's session:** threads share linear memory only, each thread is a store of its
own, collected objects stay in their store, the host starts threads. Isoline's `docs/threads.md` and
`docs/garbage-collection.md` say the same today (at `16bb7f7cf`): shared collected objects and starting threads from
inside are out of scope.

- **Levels 1 and 2 move to linear memory**, with an allocator: a heap for each thread, and freeing from another thread.
  Strings, lists, records and functions are collected objects today. So `runtime.wat`, the data part of `src/codegen`
  and the way the host reads values are written anew. This is by far the largest part of this design.
- The port's design chose collected objects because the alternative needed "finding references on the stack". Counting
  does not: the counts are exact, and neither freeing nor the collector looks at the stack.
- **A safety net is lost.** Today a mistake in Endo's compiler cannot corrupt memory, since WebAssembly checks each
  object. In linear memory, one forgotten count is a use after free, though still inside of the sandbox, and in native
  code not even that. So today's code generator stays as a second engine for tests, and a test build fills freed
  memory and counts what is left at the end.
- After a failed check, the counts held by the calls that were left are lost. A script ends anyway. At the prompt, the
  shell looks through its values between two commands and frees what nothing holds, with the same "visit the parts".
- A thread starts with a copy of the values at the top level, not by running that code again.
- Stopping a thread wakes it and lets it throw. `Store::interrupt()` would end its store without cleanup.
- Functions of the host are called by several threads at once, so environment, working directory and output need locks.
- A module's memory is shared or not when it is compiled, and a shared one costs more in the interpreters. Whether
  everything is always shared, or the library exists twice, is decided by a measurement.
- Nothing here has been measured for Endo. Before level 1 moves, a trial has to compare time, size and start.

## What changes for programs of before

After the move of level 1, nothing: values look the same. The changes come from rules, and **these should come early**,
with the conversion of the files at the switch or right after it, so that nothing is written that has to change later:

| # | Rule | Who meets it |
|---|---|---|
| E1 | `gc` on types that can form a circle, although all is still collected; the effect `gc` | nobody in the repository |
| E2 | Holding counts as using | functions that hold a `ref` and do not say `state` |
| E3 | `f64` without not-a-number, `ieee64` | two tests, `list_sort_nan` and `max_min_abs` |
| E4 | An open file has one owner: `(h, h)`, `[h; h]` and a lambda that outlives the file's name are errors. Task 3 of 1.2 accepts `Some (h, h)` | nobody: six files in the tests and examples open a file, and none does this |
| E5 | Reserved words, each only in its position where possible: `own`, `gc`, `change`, `crosses`, `unsafe`, `extern`, `ieee32`, `ieee64` | nobody: no name in the strict tests, the examples and the library |
| E6 | `process` implies neither `state` nor `gc`, `threads`, `shared` | functions with `process` that also use a `ref` or property and rely on the one word |
| E7 | No operation tells whether two values are the same object, or when one is freed | true today; stays so |

Later, `let manual` becomes an error or superfluous, and `endo check --fix` can rewrite it. A script with `let use` and
arms stays as it is.

## From the comparison with Rattle

| Topic | Place |
|---|---|
| Limits on effects (paths, hosts, programs) and on imports | A plan of its own after 1.2, on D18. Lock levels use the same mechanism, so it comes first |
| Own types that must be finished | Here: `own type … closed by` |
| Warnings about contracts that promise nothing | Plan 1.3 |
| A page on what is trusted and which holes are known | A page in the documentation, started now and extended by each stage |

## Stages

| | Part | Needs | Can be left out at first |
|---|---|---|---|
| A | The early rules, the page on trust | 1.2 | |
| B | `own`, `change`, `closed by`, `Buffer` | A, and the engine's part for `change` parameters and `Buffer`. **No change of memory:** it works on today's collected objects | `own 'a` in user functions, paths with `[i]` |
| C | Level 1 and 2 in linear memory, the collector for `gc` | A, and a trial | reuse in place beyond the simple cases |
| D | Threads, locks, atomics | B, C, limits on effects | `Thread.scope`, channels, computed levels |
| E | Proofs for floats, indices of buffers, levels, `old` | 1.3 and the verifier | |
| F | `unsafe`, `extern` | Isoline makes native code | |

B is useful alone. C is the risk. If its trial fails, B stays, and D has to be thought
over: without shared values, threads could only copy.

## What this does not give

- No proof that programs are free of races in a wider sense: two correct locked steps with a gap in between are still
  a mistake in logic. No fairness, and no promise about time.
- No protection from running out of memory or stack; no graph structures without `gc`, indices or names; no returned
  places; no owned value in a stored function.
- No survival of a failed check in one handler of a server. Proving the checks away is the answer.
- The checker itself is trusted. Its rules are argued here, not proven, and each refused example becomes a test.

## Open questions for the owner

1. **Whose collector serves `gc`?** Recommended: our own in linear memory, not Isoline's, because the latter cannot
   release counted values. This differs from the first idea.
2. **Is it acceptable that a function cannot return a place inside of a buffer?** Recommended: yes. It is what keeps
   lifetimes out of the language. Rust's way can be added later without breaking programs, but not taken away.
3. **Threads only as calls that wait, without start and await?** Recommended: yes at first.
4. **Does infinity stay a value of `f64`?** Recommended: yes.
5. **Do E1 to E6 come with the switch?** Recommended: with the conversion if they are ready, otherwise directly after.
   They must not hold it up.
