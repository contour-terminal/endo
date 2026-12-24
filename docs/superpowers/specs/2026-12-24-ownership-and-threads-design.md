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
the signature, or in a parameter lent for changing, gets `state`, and a `lazy` or `seq` written there is an error. A function that comes out *as* an `'a`, as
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
- Space: today an element of a `list<i64>` takes 40 bytes (a cell of 24, a box of 16; computed from the layouts). With
  4-byte pointers and typed cells it would be 24. A copying collector also needs room for a second copy; counting does not.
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
- An owned value at the top level can only be used by top-level code. Functions take it as a parameter. Otherwise a
  callback could change what its caller has lent.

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
`process` implies all effects of today, but not `gc`, `threads` and `shared` below: a started program cannot run *our*
collector. The effect does not make a function impure for contracts; changing a `ref` does, through `state`.

### Which collector

The brief assumes Isoline's. Reading its documentation shows a problem: WebAssembly's collected objects have no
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
uses console, fs.read, net, threads, shared 0

let sizes = files |> Thread.map (fun path -> File.readAll path |> Result.map byte_length)

let (users, orders) = Thread.both (fun () -> loadUsers ()) (fun () -> loadOrders ())

let served = Lock.make 0
Thread.serve 8 (fun () -> accept listener) (fun (connection: own Connection) ->
    answer connection
    Lock.change served (fun n -> n <- n + 1))
```

- `Thread.serve count next handle` calls `next` in the calling thread until it gives `None`, and hands each value to one of
  `count` threads. This is what a server needs.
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
| `lazy` | yes. Two threads may compute it at once; the first result stays. The body is pure, so nobody can tell |
| Owned | handed over: yes. Lent for reading: yes, if its parts cross. Lent for changing: no |
| `FileHandle` and other handles of the system | handed over only: reading moves a position that the type does not show |
| `Lock`, `Atomic` | yes, that is their purpose |

**Why no data race can be written.** Two threads can reach the same memory only through immutable values, through owned
values that are lent for reading (which nobody can change meanwhile), or through a `Lock` or `Atomic`. A thread's function
cannot have `state`, so it reaches no outer `ref`, top-level `let mut` or property of the shell; a `ref` that it makes
itself is fine. A local `ref` of the function around it counts as `state` here.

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
  thread that takes a `str` out of a lent `Buffer<str>` changes the count of that `str`. A `Buffer<f64>` has nothing to mark.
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
