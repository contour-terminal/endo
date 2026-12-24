# Ownership, threads and memory in Endo

Status: proposed, waits for the owner's approval · 2026-12-24, reworked after a full review

This extends the [approved design](2026-12-22-strict-verified-language-design.md) ("the spec") and [plan
1.2](../plans/2026-12-24-strict-effects-1-2.md) (its decisions are D1 to D19). **Decided** marks what the owner decided
on 24 December. Library functions that do not exist yet are examples.

## On one page

Endo stays the language of the shell, and becomes one for servers and systems too. One language, three levels of memory:

<!-- endo-no-check -->
```endo
type Person = { name: str; age: i64 }                       // 1. a value: as today, freed when nobody uses it

own type Connection closed by Connection.close =            // 2. one owner; closed when the owner is done
    { socket: Socket; mut received: i64 }

gc type Node = { name: str; next: ref<option<Node>> }       // 3. can point back at itself; needs a collector
```

| Endo | In the words of C++ |
|---|---|
| level 1 | an immutable `shared_ptr`, whose counts the compiler mostly removes |
| `numbers: Buffer<i64>`, lent | `Buffer const&`, but it can never dangle |
| `numbers: mut Buffer<i64>`, lent for changing | `Buffer&` that nobody else can use meanwhile; the call says `(mut numbers)` |
| `connection: own Connection`, handed over | a moved `unique_ptr`; using the old name is an error |
| `closed by f` | the destructor |

<!-- endo-no-check -->
```endo
uses console, net, threads, shared 0, diverge

let total (numbers: Buffer<i64>): option<i64> = …               // looks
let append (numbers: mut Buffer<i64>) (n: i64): unit = …        // changes
let served = Lock.make 0

Thread.serve 8 (fun () -> accept listener) (fun (connection: own Connection) ->
    answer connection                                           // lent
    Lock.change served (fun n -> n <- n + 1))                   // the only way to the number
                                                                // the connection is closed here
```

No use after closing, no change behind somebody's back, no data race and no circle of locks: errors when compiling. A
script that uses none of these words looks as it does today. **The price of this simplicity: a reference cannot be kept
or returned.**

**What it costs.** The runtime module and the data part of the code generator are written anew, since values move from
WebAssembly's collected objects to linear memory. Afterwards a mistake of *our compiler* can corrupt the memory of the
program, which is impossible today. Level 2 can be built before that, threads cannot.

## Goals and non-goals

- A program that does not say `gc` never runs a collector while it runs. **Decided.** At the prompt, something very much
  like one runs *between* commands after a failure, see [Costs](#costs).
- What cannot be shown stays a check at run time, also in native code. **Decided.** All that is trusted can be listed.
- Not a goal: to express all that Rust can without a copy; threads that outlive their call; `async`; weak references;
  promises about time; to prove the checker, the compiler, the allocator or Isoline correct.

## Level 1: values that are counted

Each object has a count of its users. A function that only looks does not count, and at its last use a value is handed
on. This is the method of Koka (Perceus) and Lean 4. The type tells whether counting is enough, by one invariant:

> **A value whose type shows no `ref` and no function with `state` reaches no `ref`.**

Immutable values hold only older values, so only a `ref` can close a circle. A `ref` cannot hold functions (the spec).
What could break the invariant is a function, `lazy` or `seq`, because its type does not show what it holds. So:

- **Holding counts as using.** Such a value holds the outer names in its body, also those of the top level, and the
  arguments that it was given. If the type of one shows a `ref` or `state`, a function has `state` too, even if it only
  passes the value along. A `lazy` or `seq` must be pure, so there it is an error. A `ref` that stays local keeps its
  exception (D9).
- **In generic code, the body decides.** A value whose type contains `'a` may hold a `ref`. If a `lazy` or `seq` holds
  such a value, or a function does that leaves the body, then `'a` gets the limit `crosses`: no `ref`, no `gc`, no
  `state` in it. It is inferred for private functions and written for exported ones, like `ordered`. For a function
  parameter that is held, the effects of the parameter count (D2); a `lazy` or `seq` can hold it only if its type states
  them.

<!-- endo-no-check -->
```endo
let hide (x: 'a) (wrap: lazy<i64> -> 'b): 'b = wrap (lazy (snd (x, 1)))    // so: 'a: crosses
let r: ref<option<lazy<i64>>> = ref None
r <- Some (hide r (fun l -> l))       // would be r -> lazy -> r, and no type shows it
// error: 'hide' keeps its first argument in a lazy, so it cannot be a ref
```

[Appendix A](#a-why-level-1-has-no-circles) goes through all kinds of values.

### Reuse in place

If the count is 1, `map` or `{ p with age = 31 }` may write into the old memory. Koka and Lean can do this freely,
because there every way through a program is in its code. Endo has a jump that is not: after a failed check, `exit` or
Ctrl-C, `finally` blocks, closing functions and the next command of the prompt still run, and read names.

<!-- endo-no-check -->
```endo
let mut xs = [1; 2; 3]
try
    xs <- xs |> map (fun x -> 10 / (x - 2))       // fails at the second element
finally
    println xs                                    // must print [1; 2; 3]
```

**The rule: every place that can still be read, also after such a jump, keeps a count of its own.** So a name is handed
on at its last use only if it is a local name or parameter of this function that no `finally` around the use mentions,
also not through a local function. These places always keep their count while a new value is built from them:

- names at the top level, the content of a `ref`, a field or element of an owned value,
- what a `mut` parameter stands for, since it is a name of the caller,
- a local name that a `finally` mentions, and in a lambda every name from outside.

Then the count is at least 2, and `map` copies. No analysis across functions is needed: whoever finds the count 1 is the
last one who can read the value. The new value is complete before it is written into the place, and only then the old
one is released. For the same reason a function that "only looks" gets its own count when the value comes from a place
that can be written meanwhile: a top-level `let mut`, a `ref`, or a `let mut`, `mut` parameter or field that a function
given to the same call changes. So `xs |> each (fun x -> xs <- [])` is fine, and `each` walks through the old list: a
level 1 argument is read before the call, and is a value of its own, not a loan.

The price: `state <- update state` at the top level, or on a `ref`, copies what it changes. That is the most common way
to write it. A loop over a local `let mut` in a function reuses. Who needs changes in place for sure takes a `Buffer`.

### The rule for `gc`

**A type needs the mark if a value of it can hold a `ref` whose content can hold a value of the type again.** The
checker walks fields, cases, type arguments and contents of `ref`:

<!-- endo-no-check -->
```endo
type Tree = { label: ref<str>; children: list<Tree> }       // no mark: a ref<str> leads nowhere
type Cell<'a> = { content: ref<option<'a>> }                // no mark: not a circle for every 'a
type Loop = { self: Cell<Loop> }
// error: a 'Loop' can reach itself through 'self', so counting alone would never free it
//   fix: write 'gc type Loop', or refer to others by a number or a name
```

A generic type needs it only if there is a circle for every argument; otherwise the type that closes the circle does.
`gc` on a type that needs none is an error. **Today's `ref`** stays, as a counted cell. The only declared type with a
`ref` in the repository, `Account`, needs no mark.

## Level 2: values with one owner

### Lending ends with the call

Rust lets a reference be stored and returned, and pays with lifetimes in types. Hylo's references live only as long as a
call or a use. **Endo takes Hylo's rules for parameters**:

1. **One owner.** An owned value belongs to one name, field or element.
2. **Lending ends with the call.** A lent value can be read, matched and passed on, not stored, returned or kept.
3. **Many readers or one changer.** While a name is lent for changing, nobody else can use it or a part of it. While an
   owned value is lent for reading, nobody can change it.
4. **Handed over is gone.** The old name cannot be used afterwards.

| | Endo | Hylo | Rust |
|---|---|---|---|
| Lifetimes to write | never | never | sometimes, also in types |
| Give out a *place* in a buffer | no: pass a function that gets it, or return an index | yes, through subscripts, for the time of a use | yes |
| Types that hold a reference, such as an iterator or a lock guard | no | only in a limited form (we are not sure of the details) | yes |
| To the prover, a change is | value in, value out | the same | needs a model of later writes |

It costs less than it seems, because most of what one wants to return is level 1 and simply counted: `Buffer<str>` gives
out a `str` without a copy. A parser keeps its input as `str`, and a position. So: **no returned places**. Subscripts
like Hylo's can be added later, as syntax for "pass a function".

- What is written: `own` and `mut` at a parameter, `mut` at the call. If a word is missing, the error has the line. The
  word is `mut` and not `change`, because it is reserved already and known from `let mut`.
- Only a `let mut` or a `mut` parameter can be lent for changing. This works for every type, also `mut i64`, and
  replaces many uses of `ref`. The type has to be the same: a `Port` cannot be lent as `mut i64`, which could write
  70000 into it.
- A path names a part: `mut c.pending`, `mut rows[i]`. Two different fields can be lent for changing at once, two
  elements cannot, since `i == j` is possible; `Buffer.swap (mut rows) i j` does that.
- **Fields.** A field declared `mut`, only in an `own type`, is written with `c.received <- v`, through a `let mut` or
  `mut` name. A `where` of the type is checked at the end of each statement that wrote a field. So a closing function
  that runs after a failed check can rely on it.
- **A top-level `let mut` is lent for changing by value**, since functions can reach it too: the callee gets the value,
  and the name gets the result when the call returns. The content of a `ref` cannot be lent for changing at all.
- A `match` on a name lends the parts to the arms. If an arm gives a part on, the `match` takes the value apart, and the
  name is gone. On a new value, the arm is the owner, as in the spec.

### Finishing

**The end of the owner finishes the value, without a word, on every way out**, also through `?`, a failed check, `exit`
and Ctrl-C, in the reverse order of making (question 1). `closed by f` names the function that does it, as `File.close`
in today's catalogue; without it, only memory is freed. There is no second notion beside 1.2's ownership (D14, D19).

- The owner is a name, an `own` parameter, or whatever holds the value: a pair of two files closes both.
- A value that is handed over on some ways only is finished on the others. Where the ways meet again, its name is gone.
- Another function may finish it earlier by taking it over: `commit (t: own Transaction)`. `Transaction` is `closed by`
  `Transaction.rollback`, so whoever forgets to decide rolls back.
- **Each end is a call.** Wherever a value ends without a word (the end of its owner, an assignment over it, leaving
  early), the closing function counts as called *there*, with its effects and the levels of its locks. Handing a value
  to a generic function counts as closing it, too, since it may end in there.
- Only the file that declares a type with `closed by` may take it apart.
- A loop cannot hand over a value from outside of it. A `finally` can only use what its `try` does not hand over.

`let use` says the same and stays for today's programs. **`let manual` goes**, because its purpose is now the normal
case:

<!-- endo-no-check -->
```endo
let manual file = (File.open path "r")?    // before: "somebody else closes it", and nobody checks that
let file = (File.open path "r")?           // after: 'Ok file' hands it to the caller; otherwise it is closed here
```

### Lambdas

A parameter `f: 'a -> 'b` without `uses` may only be called or passed on in the same way (the spec). So a lambda **that
is given directly to such a parameter, in a call that gives all parameters of the definition**, ends with the call, and
may use owned and lent names and `let mut`. This is decided after pipes are taken apart: `x |> f a` is the call `f a x`.

<!-- endo-no-check -->
```endo
lines |> each (fun line -> if byte_length line > 80 then append (mut long) line)      // fine

let collect = each (fun line -> append (mut long) line)
// error: this waits for one more argument, and until then it would keep 'long', a 'let mut' from outside
```

- A partial application, a `>>`, a `lazy`, a `seq` or any other value that holds such a lambda is an error. So is giving
  it to a type variable, as in `id (fun () -> total numbers)`.
- **It lends what it uses, for the whole call:** for reading what it reads, for changing what it changes. Two functions
  given to one call lend at the same time, since one may run inside or beside the other. This also refuses the harmless
  `choose flag (fun () -> n <- 1) (fun () -> n <- 2)`.
- It cannot hand over an outer name, since it may run twice. The value goes along as an argument, as in the pool
  [below](#locks).
- One that changes an outer name cannot have a parameter that contains a function, `lazy` or `seq`: through it, the
  lambda could be entered again in the middle of its change. Swift has a rule for the same hole (SE-0176). It is also
  not pure.
- A local function that uses such names follows the same rules, and naming it counts as using what it uses. **In a
  script, top-level functions count as local ones**, so a helper may write to the script's log file. In modules and
  session files, functions take owned values as parameters.
- A private function may keep `f`, so there the checker finds out. Library functions that keep one, such as
  `Completion.register`, need a mark.

### Generic functions and containers

A list, option, tuple, result or generic record that contains an owned value is owned itself. A type that is *declared*
with an owned field has to say `own type`. A `ref`, `lazy`, `seq` or `gc` type cannot contain one.

| A type variable | accepts | because the body |
|---|---|---|
| `'a` | levels 1 and 3 | may copy it, keep it or drop it |
| `'a: lent` | all levels | only looks: it never copies, keeps, returns or drops an `'a`. For `length`, `each`, `exists`, `fold`, `isSome` |
| `own 'a` at a parameter | all levels | is checked as for an owned type, so `(x, x)` is an error: constructors, `Option.map`, `Buffer` |

`lent` is inferred like the other limits, and written in exported signatures. So `length connections` and
`connections |> each (fun c -> ping c)` work. `filter` and `sort` do not: they would need a second owner.

## Level 3: `gc`

A `gc` type is used like any other. Its values are counted too, and a collector of our own finds the circles that
counting leaves behind. It runs only when a value of a `gc` type is *made*. That is the effect `gc`, so **a `uses` line
without `gc` is the promise not to use the collector**. The effect does not make a function impure; the table of effects
gets a column for that. Why not Isoline's collector: [appendix B](#b-whose-collector). In short: it has no finalizers,
so a collected `Node` could never release the text that it holds.

## How the levels meet

| Holder → content | Level 1 | `own` | `gc` |
|---|---|---|---|
| Level 1: list, record, … | counted | the holder is owned too | counted; may now lie on a circle |
| `ref` | counted; no function | error | counted |
| `lazy`, `seq` | counted | error | error, a `gc` value has a `ref` |
| `own` | counted, released with the owner | finished with it, last field first | counted |
| `gc` | counted | error: nobody knows when it ends | the normal case |
| `Lock` | without `ref`, function, `lazy`, `seq` | fine; with `closed by` in it, the lock is owned too | error |

## Threads

### Starting and waiting

**Threads are started by calls that return when all of them have ended.** No thread outlives its call, and there is no
handle to await. With this, the rules for lambdas need no addition: a thread may read what the caller owns.

<!-- endo-no-check -->
```endo
let sizes = files |> Thread.map (fun path -> File.readAll path |> Result.map byte_length)
let (users, orders) = Thread.both (fun () -> loadUsers ()) (fun () -> loadOrders ())
```

- `Thread.serve count next handle` calls `next` in the calling thread until it gives `None`, while `count` threads
  handle the values.
- What this cannot say: start here, await there. `Thread.scope` with handles can follow later. It needs one more rule:
  what a thread borrows stays lent until the *scope* ends.
- Results come in the order of the input. Starting threads has the effect `threads`. Jobs at the prompt are processes,
  and have nothing to do with this.

### What may cross

The limit `crosses` stands at a type variable or a function parameter:
`map<'a: crosses, 'b: crosses> : (f: 'a -> 'b crosses) -> list<'a> -> list<'b> uses threads`.

| Value | Crosses? |
|---|---|
| Level 1 without a `ref`; `Lock`, `Atomic` | yes, shared without a copy. An owned lock is lent |
| `ref`, `gc`, and whatever contains one | no; the hint names `Lock` |
| A function | if it has no `state`; by the invariant it then holds no `ref` |
| Owned, handed over | yes, if its parts cross and its closing function has no `state` |
| Owned, lent for reading | yes, if its parts cross. **A type without visible parts, such as `FileHandle`, does not**, unless its declaration says so: reading a file moves its position |
| Owned, lent for changing | no |

**Why no data race can be written.** Threads reach the same memory only through immutable values, through owned values
that nobody can change meanwhile, and through a `Lock` or `Atomic`. A thread's function cannot have `state`, so it
reaches no outer `ref`, top-level `let mut` or property; here a local `ref` of the function around it counts as `state`
too.

For this, `process` must not imply `state`: a function that says `uses process` could otherwise hide a changed `ref`.
That is now part of plan 1.2. The commands that change the session, such as `source`, get `state`. And two threads share
one working directory and one environment, so `cd` and `Env.set` should have `state` as well (question 3).

### How values are shared

Counting with atomic operations is slow, so an object is counted that way only after it was **marked** as shared, as in
Lean and Koka. Every way to a second thread has to mark; each of these four is a test:

1. **Crossing.** The value and all it holds are marked before a thread gets it, handed over or only lent, also while
   threads run, as in `Thread.serve`: a thread that takes a `str` out of a lent `Buffer<str>` counts that `str`.
2. **Into a `Lock`.** What a change put into the content is marked before the lock is released.
3. **A `lazy` that was marked.** One thread takes the body out with one atomic exchange and computes; others wait. The
   value is marked before it is stored. If the body fails a check, it goes back, and the program stops. The wait cannot
   be part of a circle, see appendix C.
4. **What a thread reaches without crossing.** Each thread has its own copy of the top-level *names*; the objects are
   the same. They are marked when a thread is started, those that are new since the last time. Constants in the code and
   the library's data are never counted.

`Atomic` exists for whole numbers and `bool`, with sequentially consistent operations only.

### A mistake in a thread

- An `Error` is a value: `Thread.map` gives a `list<result<…>>`, and an unused `result` is an error already.
- A failed check stops the program, as everywhere (the spec): the other threads are stopped as by Ctrl-C, and values are
  finished. So one failed check in a handler ends a server (question 2).
- A `Lock.change` that is stopped in the middle leaves the lock *broken*. Only cleanup code can still ask for it, and
  gets an error that is printed. Nobody sees half a change.

### Locks

A lock is used through a function that gets its content, so there is no guard to forget. `read` is like
`change : (lock: Lock<'a, 'n>) -> (f: mut 'a -> 'b uses shared above 'n) -> 'b uses shared 'n`.

**Levels.** Each lock has a number, 0 if nothing is said. Who holds a lock can only take one with a *higher* number.
`uses shared 10` says "takes locks, none below 10", and `uses shared` "only atomics". It is D18's limit beside an
effect, inferred, and written by `--fix`.

<!-- endo-no-check -->
```endo
let stock = Lock.at 10 emptyStock           // : Lock<Stock, 10>
let journal = Lock.at 20 emptyJournal

let sell (item: str): unit
    uses shared 10
  = Lock.change stock (fun s ->
        remove (mut s) item
        Lock.change journal (fun j -> append (mut j) item))         // 20 > 10: fine

Lock.read journal (fun j -> sell (last j))
// error: 'sell' takes locks from level 10, and 'journal' with level 20 is held here
```

- While a lock is held, three things are refused: `threads`, `diverge` (and so `process`), and calling a function whose
  effects are not stated.
- **A lock whose content has a `closed by` type is owned itself.** It has one owner, is lent to the threads, and ends
  with its content at the owner's end. There, closing is checked as a call like any other. Without this rule, it would
  end with its last user, which is no place in the program. The price: such a lock cannot be inside of a level 1 value.
- A value that ends inside of `Lock.change` is closed with the lock held. So its closing function may only take locks of
  higher levels, and must not have `threads` or `diverge`.
- The checker alone handles levels that are written as numbers. Computed ones, such as a lock for each account, need Z3;
  until then a check at run time compares them and stops with a message instead of hanging. They can come later, as can
  `Lock.changeBoth a b f` for two locks of one level.
- [Appendix C](#c-why-levels-are-enough) shows why this is enough.

A pool of connections, as every server needs it:

<!-- endo-no-check -->
```endo
let pool = Lock.at 10 (openAll 8)                 // Lock<Buffer<Connection>, 10>: owned by the script

let answer (query: str): result<str, Error> uses net, shared 10 =
    match Lock.change pool (fun free -> Buffer.pop (mut free)) with
    | Some connection ->                          // ours now: no lock is held while we ask
        let reply = ask connection query
        Lock.changeWith pool connection (fun free c -> Buffer.push (mut free) c)        // 'c' is handed over
        reply
    | None -> Error noneLeft

let replies = queries |> Thread.map answer        // lends 'pool' to all threads; it ends with the script
```

If a check fails in `ask`, the thread is the owner and closes its connection.

**Not covered:** waiting for a socket, pipe, process, file lock or person. Two threads that talk through a socket can
still wait for each other. Channels are left out at first; receiving from one would have the effect `diverge`.

## Floats without not-a-number

**`f64` and `f32` never hold not-a-number. Infinity stays a value** (question 5). The type promises it, not the
operator.

| Operation | Can give not-a-number |
|---|---|
| `a + b`, `a - b`, `a * b`, `a / b`, `a % b` | infinity minus infinity, 0 times infinity, 0 / 0, infinity / infinity, `% 0`, infinity `%` |
| roots, logarithms, `**`, sine and the like | outside of their domain |
| negation, `abs`, `min`, `max`, rounding, from a whole number; `x + c`, `x * c`, `x / c` with a literal `c` that is not 0 | never |

- All others are duties to prove, and until then a check. It passes through `+ - * /` and negation, so **the check
  stands where the value leaves them**: before a comparison, a call, a conversion, a store. It cannot stand later:
  `(0.0 / 0.0) > 1.0` is `false`, and C's `pow(nan, 0)` is 1.
- Every `f64` that comes from the host is checked too, such as `ProcessInfo.cpu`.
- `ieee64` and `ieee32` are the raw types, for bytes, for C, and where not-a-number is wanted. `f64 x` converts with a
  check, `tryF64 x` gives an `option`. They compare by IEEE 754, and are not `comparable` or `ordered` in generic code.
- `==` on `f64` becomes an equivalence and `<` a total order, so `sort` needs no special case. **It is not equality:**
  `0.0 == -0.0`, but `1.0 / 0.0` and `1.0 / -0.0` differ. The prover must not replace one by the other, and a hash must
  give both the same number.
- With infinity, proving `a - b` needs `isFinite` in a `requires`. Until then an average of variables is one more "place
  that needs a proof", and `sum xs / f64 (length xs)` stops for an empty list instead of giving `nan`.

## Raw memory

Left out until there is native code; only the words `unsafe` and `extern` are reserved. Whatever comes will weaken the
spec's "`assume` is the only way round a proof", so it needs a decision of its own.

## What the runtime needs

**ASSUMPTION, to be confirmed by the engine's session:** threads share linear memory only, each thread is a store of its
own, collected objects stay in their store, the host starts threads. Isoline's `docs/threads.md` and
`docs/garbage-collection.md` agree with this at `16bb7f7cf`.

- An allocator in linear memory, with a heap for each thread and freeing from another thread. `runtime.wat`, the data
  part of `src/codegen`, and how the host reads values are written anew.
- Today's code generator stays as a second engine for tests, and a test build fills freed memory and counts what is
  left.
- A closing function runs after a jump, so each owned value with one needs code for that way out.
- Stopping a thread wakes it and lets it throw; `Store::interrupt()` is a trap and would skip cleanup. Functions of the
  host are called by several threads at once.
- Whether every module uses shared memory, or the library exists twice, is decided by a measurement.
- Pointers have 4 bytes: at most 4 GiB for a program with all its threads. Native code can decide anew.

### Costs

Nothing here was measured for Endo. A trial has to compare time, size and start before level 1 moves.

- **The prompt gets a collector.** After a failed check or Ctrl-C, the calls that were left have counts that nobody
  gives back. So before the next command, the shell walks through *all* values of the session, counts them anew, and
  frees the rest. That is a full mark and sweep, also for users who never write `gc`. A script just ends.
- **Shared is for ever.** A marked object is counted with atomic operations and never reused in place, also after the
  threads have ended. So one `Thread.map` over a table makes later changes of its parts copy. The same holds for level 1
  values in a `Lock`; only owned content changes in place there.
- **Marking takes time** in proportion to the value. For an owned buffer it is not "once": what was added since has to
  be marked at the next call, so the buffer keeps a flag or is looked through again.
- **Each thread is a store with every module of the session**, at the prompt one for each command so far. That needs a
  pool of threads that stay ready.
- Counting itself, and a branch at each count. The Koka paper reports a tree benchmark within 10 % of C++'s `std::map`,
  but through a C compiler and a tuned allocator; here all goes through Isoline's compiler.
- Freeing a long list takes time in proportion to its length, where its last user is done, and must not recurse. In
  return, an element of a `list<i64>` would take 24 bytes instead of 40 (computed from the layouts).

## Rules that come early

So that no program is written that has to change later:

| # | Rule | When | Who meets it |
|---|---|---|---|
| E1 | The mark `gc` on types that can form a circle. The effect comes with level 3 | with the switch | nobody in the repository |
| E2 | Holding counts as using, with the limit `crosses` | Task 4c of 1.2, or later with a run of `--fix` | functions that hold a `ref` without `state` |
| E3 | `ieee32`, `ieee64` reserved; a constant such as `0.0 / 0.0` is an error; `parseF64 "nan"` gives an `Error` | with the switch. The checks need the engine and come later | two tests |
| E4 | `Some (h, h)` is an error, `'h' is given on twice` | Task 3 of 1.2, which accepts it today | nobody |
| E5 | Reserved: `own`, `gc`, `crosses`, `lent`, `unsafe`, `extern`, where each can stand | with the switch | nobody |
| E6 | `process` implies everything except `state` | **in 1.2 now** (R153) | few: a file that uses both |
| E8 | `cd`, `Env.set`, `let export`, `set`, `unset` have `state` beside `env` | 1.2, if question 3 says yes | scripts that change the folder |

A function that closes its argument cannot say so before `own` exists. Such programs do change later; `--fix` can add
the word. None of this may hold up the switch.

## Stages

| | Part | Needs |
|---|---|---|
| A | The early rules, the page on trust | 1.2; E3's checks: a new mark in the tree, and the engine |
| B | `own`, `mut`, `closed by`, `Buffer`, on today's collected objects | A, and the engine for `mut` parameters and `Buffer` |
| C | Levels 1 and 2 in linear memory, the collector and the effect `gc` | A, and a trial that shows it is worth it |
| D | Threads and locks with written levels; later `Atomic`, computed levels, `Thread.scope`, channels | B, C, limits on effects |
| E | Proofs for floats, indices and levels; `old n` in `ensures` for `mut` parameters | 1.3 and the verifier |
| F | Raw memory | native code, and a decision |

If the trial for C fails, B stays, and threads could only copy.

**From the comparison with Rattle:** own types that must be finished are here, as `closed by`. Limits on effects (paths,
hosts, programs) and on imports get a plan of their own after 1.2, on D18; lock levels use it, so it comes first.
Warnings about contracts that promise nothing belong to plan 1.3. What is trusted, and which holes are known, becomes a
page of the documentation, started now.

## What this does not give

- Two correct locked steps with a gap in between are still a mistake in logic. A thread may wait long for a lock. Memory
  and stack can run out, and a list can keep growing.
- The checker is trusted. Its rules are argued here, not proven; each refused program here becomes a test.

## Questions for the owner

1. **Does the end of the owner finish a value silently, like a destructor?** Recommended: yes. The alternative is an
   error until it is written. That shows every closing, and makes scripts longer.
2. **Does a failed check in one handler end the whole server, until proofs exist?** Recommended: yes for now, knowingly,
   and as the first thing to look at again. If only this handler failed, it could leave broken locks that others need.
3. **Do `cd` and `Env.set` count as `state`?** Recommended: yes, since all threads share both. It changes the approved
   table of effects, and has a price: a script with `& cd build` then needs `uses env, state`.
4. **Is it acceptable that references cannot be kept or returned, and that threads exist only as calls that wait for
   them?** Recommended: yes. In C++ words, there is no `Connection& find(…)`, no iterator or `span` as a member, no
   `lock_guard`, no `std::thread` that is joined elsewhere. Instead: an index or a function, a position, `Lock.change`,
   `Thread.both`. Both can be loosened later without breaking programs: stored references as new types with lifetimes,
   for which checker and prover grow a lot, and `Thread.scope` as a new call. Only threads without any scope cannot be
   added so: they would break the argument about locks.
5. **Does infinity stay a value of `f64`?** Recommended: yes. Without it, each `+` and `*` could fail by overflow. With
   it, some proofs need `isFinite`.

<!-- endo-no-check -->
```endo
// 1. Recommended: closed after the second line. Else an error: write 'let use' or 'File.close file'.
let file = (File.open path "r")?
File.readLine file

// 2. Recommended for now: one client that sent nothing ends all connections.
Thread.serve 8 next (fun (c: own Connection) ->
    reply c (100 / c.received))

// 3. Whose folder is read? Recommended: with 'state', this is an error.
let inFolder (dir: str) = (& cd (dir); ignore (File.readAll "notes.txt"))
dirs |> Thread.each inFolder

// 4. Not 'Connection& busiest(…)', but its index. Not a thread and a join, but one call.
ping connections[busiest connections]
let (table, _) = Thread.both (fun () -> loadTable ()) (fun () -> warmUp ())

// 5. Recommended: (inf, inf). Else a failed check, as for whole numbers.
println (1.0 / 0.0, 1e308 * 10.0)
```

## Appendix

### A. Why level 1 has no circles

| Value | Can it reach itself? |
|---|---|
| number, `str`, list, tuple, record, union, option, result | no: it holds only what existed before it |
| function, partial application | no, for the same reason. **A duty for the compiler:** a local `let rec f … and g …` holds itself today. Instead, the group shares one object with what it captures from *outside* |
| `lazy` | no: it changes once, but to a value made only of what its body holds, which is older. `let rec` is only for functions |
| `seq`, top-level `let mut` | no: the first remembers nothing, the second is a root and no object |
| `Lock` | it changes, but its content holds no function, `lazy`, `seq` or `ref`, and the rule for `gc` covers types that lead back to the lock. There the mark does not help, since `gc` does not cross: use numbers or names |
| `ref` | **yes.** Its content holds no function (the spec), and by the invariant a `lazy` or `seq` in it holds no `ref`. So the types show every circle |

The limit is decided in the body, where the `lazy` or function is *made*, because a hidden `ref` can leave in many ways:
in the result, through a callback, in a declared type such as `{ get: lazy<i64> }`, or in a parameter lent for changing.

### B. Whose collector

| | Isoline's | Our own, in linear memory |
|---|---|---|
| A `Node` that holds a `str` | the standard has no finalizers, so nobody lowers the count: a leak, or each text is copied | works |
| `list<Node>` | linear memory cannot hold a collected reference: a second kind of list | works |
| How it finds garbage | from the roots, exact | takes counts away along the edges, and looks at what reaches zero ("trial deletion", Bacon and Rajan). It never looks at the stack |
| Many circles | faster | slower; how much is not known |
| Native code | needs that collector there | the same code |

Ours only needs to look at objects that can lie on a circle, by one bit in the header. The bit is set on every `ref` and
every value of a `gc` type when it is made, and on whatever is made holding an object with the bit. A `ref` needs it
even when it is empty, since it can be filled later, by code that does not know the type. The cost is one more look at
the parts of each new object, in every program.

### C. Why levels are enough

Suppose some threads wait in a circle. A thread waits for threads that it started, for a lock, or for a `lazy` that
another one computes. The last needs no level, even while a lock is held: the body of a `lazy` is pure, so whoever
computes it takes no lock and starts no thread, and waits at most for a `lazy` that is older. This rests on the
invariant of level 1. If the body has a measure that is not proven yet, it may run forever, and those who wait for it
hang, too; that is no circle, but it hangs. Whoever waits for its threads holds no lock, because `threads` is refused
while one is held. So only the thread that started *it* can wait for it, and that one holds no lock either; this leads
up the tree of calls and never back. What is left are threads that wait for locks, each for a higher level than all it
holds, and that is no circle.

This needs that the checker sees every place that takes a lock, also the closing functions that nobody wrote a call for.
Hence "each end is a call", and an owner for each lock with `closed by` in it. When that owner ends, no thread uses the
lock any more, since threads end with their call. One duty for the runtime: if all threads of the pool are busy, a
thread that waits for its own runs them itself.

### D. More programs that are refused

<!-- endo-no-check -->
```endo
// A buffer that moves while somebody has a place in it: the lambda enters itself through 'again'.
// (The plain form, 'Buffer.each rows (fun row -> append (mut rows) row)', is refused by rule 3.)
let twist (f: (unit -> unit) -> unit): unit = f (fun () -> f ignore)
twist (fun again -> Buffer.update (mut rows) 0 (fun row -> again ()))
// error: a function that changes 'rows' cannot be given a function

// 'next' runs beside the handlers.
Thread.serve 8 (fun () -> (append (mut seen) 1; accept listener))
               (fun (c: own Connection) -> println (total seen))
// error: 'seen' is lent for changing to the first function, and the second one reads it

// A closing function with a lock of its own. 'Lease' is closed by 'giveBack', which uses shared 10.
Lock.change journal (fun j -> (let lease = takeLease (); append (mut j) "taken"))
// error: 'lease' ends here, and 'giveBack' takes locks from level 10; 'journal' with level 20 is held
```
