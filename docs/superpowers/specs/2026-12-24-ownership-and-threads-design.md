# Ownership, threads and memory in Endo

Status: approved by the owner on 2026-12-24, with the recommended answer to each of the six questions

This extends the [approved design](2026-12-22-strict-verified-language-design.md) ("the spec") and [plan
1.2](../plans/2026-12-24-strict-effects-1-2.md) (its decisions are D1 to D19). **Decided** marks what the owner decided
on 24 December. Library functions that do not exist yet are examples.

## On one page

Endo stays the language of the shell, and becomes one for servers and systems too. One language, three levels of memory:

<!-- endo-no-check -->
```endo
type Person = { name: str; age: i64 }                       // 1. a value: as today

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

**What it costs, and when.** Owned types, and threads that *copy* what they are given, work on today's collected
objects. Counting instead of collecting, and sharing without a copy, come later, and only if a trial shows that they
pay: values then move to linear memory, the data part of the engine is written anew, and a mistake of *our compiler* can
corrupt the program's memory, which is impossible today. The [stages](#stages) are called (a) to (f).

## Goals and non-goals

- A program that does not say `gc` never runs a collector while it runs. **Decided; true of the running program from
  stage (e) on.** Until then it is a promise about its types and `uses` lines, while Isoline's collector runs for all
  values (question 6). At the prompt, a collection *between* commands remains, see [Costs](#costs).
- What cannot be shown stays a check at run time, also in native code. **Decided.** All that is trusted can be listed.
- Not a goal: to express all that Rust can without a copy; threads that outlive their call; `async`; weak references;
  promises about time; to prove the checker, the compiler, the allocator or Isoline correct.

## Level 1: values that are counted

From stage (e) on, each object has a count of its users; until then, Isoline collects. Programs cannot tell. A function
that only looks does not count, and at its last use a value is handed on. This is the method of Koka (Perceus) and Lean
4. The type tells whether counting is enough, by one invariant:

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

**The end of the owner finishes the value, without a word**, also when leaving through `?`, a failed check, `exit` or
the first Ctrl-C, in the reverse order of making (question 1). **Not after a trap:** when stack or memory runs out, or a
second Ctrl-C abandons cleanup, no code of the program runs any more, as in the spec. The runtime or the system then
closes open files, and a transaction is just left. `closed by f` names the function that does it, as `File.close` in
today's catalogue; without it, only memory is freed. There is no second notion beside 1.2's ownership (D14, D19).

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
counting leaves behind. It comes last, in stage (f), and runs only when a value of a `gc` type is *made*. That is the
effect `gc`, so **a `uses` line without `gc` is the promise not to use the collector**. The effect does not make a
function impure; the table of effects gets a column for that. Why not Isoline's collector: [appendix
B](#b-whose-collector).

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
- `Thread.scope`, to start here and await there, can follow. What a thread borrows then stays lent until the *scope*
  ends.
- Results come in the order of the input. Starting threads has the effect `threads`. Jobs at the prompt are processes,
  and have nothing to do with this.

### What may cross

The limit `crosses` stands at a type variable or a function parameter:
`map<'a: crosses, 'b: crosses> : (f: 'a -> 'b crosses) -> list<'a> -> list<'b> uses threads`.

| Value | Crosses? |
|---|---|
| Level 1 without a `ref`; `Lock`, `Atomic` | yes; a value is copied in (c) and shared from (e) on. An owned lock is lent |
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

### Copied first, shared later

There are four ways to a second thread. Each is a test, in both stages:

| Way | Stage (c) copies | Stage (e) shares; what it must *mark* as shared |
|---|---|---|
| Crossing, handed over or lent, also while threads run, as in `Thread.serve` | before a thread gets it. What was handed over is gone for the giver, and not closed there; a copy of a lent value is never closed | the value and all it holds. Also if it is lent: who takes a `str` out of a lent `Buffer<str>` counts it |
| The content of a `Lock` | in when the lock is taken, out before it is released, also after a failed check | what a change put in, before the release |
| A `lazy` | does not cross yet | the value, before it is stored. One thread takes the body out by an atomic exchange and computes, others wait. If the body fails a check, it goes back |
| Top-level names that the thread's function uses, also through other functions | into the new store | the objects; the names are copied. Constants in the code are never counted |

A marked object is counted with atomic operations, all others without, as in Lean and Koka.

**What is written for (c) stays right in (e).** All rules above hold from (c) on: `crosses`, no `state`, what a `Lock`
may contain, levels, and "holding counts as using", since a hidden `ref` would silently become two cells. A copy of an
immutable value cannot be told from the value. Only (c) is stricter, and (e) lifts that:

- Nothing that is copied may contain a function, `lazy` or `seq`, be it an argument, a result, or a name from outside
  that the thread's function uses.
- The function for the threads is written at the call or defined at the top level. Passing on a parameter, as in
  `let work f xs = Thread.map f xs`, has to wait.

What cannot be kept is the cost: in (c), each `Thread.map` over a large table and each `Lock.change` copies all of it.
`Atomic` for whole numbers and `bool`, sequentially consistent only, comes with shared memory in (d).

### A mistake in a thread

- An `Error` is a value: `Thread.map` gives a `list<result<…>>`, and an unused `result` is an error already.
- A failed check stops the program, as everywhere (the spec): the other threads are stopped as by Ctrl-C, and values are
  finished. So one failed check in a handler ends a server (question 2).
- A `Lock.change` that is stopped in the middle leaves the lock *broken*, and nobody sees half a change. After a failed
  check, the program marks it. **After a trap, the host has to**, for every lock that the thread held; otherwise the
  others would wait forever. Whoever waits for a broken lock or asks for it, also cleanup code, gets this error. An
  owned lock still closes its content at its end after a failed check, but not after a trap.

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

- All others are duties to prove, and until then a check. Not-a-number passes through `+ - * /` and negation, so **the
  check stands where the value leaves them**: before a comparison, a call, a conversion, a store. It cannot stand later:
  `(0.0 / 0.0) > 1.0` is `false`, and C's `pow(nan, 0)` is 1.
- Every `f64` that comes from the host is checked too, such as `ProcessInfo.cpu`.
- `ieee64` and `ieee32` are the raw types, for bytes, for C, and where not-a-number is wanted. `f64 x` converts with a
  check, `tryF64 x` gives an `option`. They compare by IEEE 754, and are not `comparable` or `ordered` in generic code.
- `==` on `f64` becomes an equivalence and `<` a total order, so `sort` needs no special case. **It is not equality:**
  `0.0 == -0.0`, but `1.0 / 0.0` and `1.0 / -0.0` differ. The prover must not replace one by the other, and a hash must
  give both the same number.
- With infinity, proving `a - b` needs `isFinite` in a `requires`. Until then an average of variables is one more "place
  that needs a proof", and `sum xs / f64 (length xs)` stops for an empty list instead of giving `nan`.

## What the runtime needs

**The engine's rules are confirmed** by its session, against Isoline at our pin `29830117c`: threads share linear memory
only, and a thread is a store of its own (`docs/threads.md`, lines 22 to 31; `docs/embedding.md`, 156 to 166); collected
objects stay in their store (`docs/garbage-collection.md`, 58); the host starts threads. One module can use both heaps,
but neither can refer into the other. Two things are open:

- **How to wake a thread that waits inside a host function**, for a file, the network or a command. Each such function
  needs a way of its own. Waiting for a lock is solved: the host wakes the thread, which looks at a flag and throws.
- **What a store with thousands of instances costs**, as at a long prompt. A session without a program takes 0.4 ms.

| Stage | Needs |
|---|---|
| (b) | the cleanup that `let use` has; a `mut` parameter is a value in and a value out |
| (c) | copying between stores without recursion, and moving a host handle to another store; the same modules in the same order in each; files, environment and output made safe in the host; locks in the host |
| (d) | an allocator; a shared memory, which reserves its maximum at once. An import must match it, so the library exists with and without sharing. Buffers are freed after a failed check too, and free lists built anew after a trap |
| (e) | [appendix E](#e-what-stage-e-has-to-build) |

Natives, commands and the shell stay as they are in all stages, since they see C++ types only.

### Costs

Of stage (c): the copies; a store with every module of the session for each thread, which needs a pool that stays ready;
and a lock that nobody uses any more is only given back when the session ends, since collected objects have no
finalizers.

Of stage (e), none of it measured, which is why a trial with closures and a trap in it comes first:

- **The prompt gets a collection of its own.** After a failed check, Ctrl-C or a trap, the calls that were left have
  counts that nobody gives back. So before the next command, the shell walks through *all* values of the session, counts
  them anew, and frees the rest, also for users who never write `gc`. A script just ends.
- **Shared is for ever.** A marked object is never reused in place, also after the threads have ended. So one
  `Thread.map` over a table makes later changes of its parts copy; the same holds for level 1 values in a `Lock`.
- **Marking takes time** in proportion to the value, for an owned buffer again after it grew.
- Counting takes a branch each time, and an atomic operation if marked. On arm64 that is a loop, because endo is
  compiled for processors without LSE; to require LSE is a decision about old processors. The Koka paper reports a tree
  benchmark within 10 % of C++'s `std::map`, but through a C compiler and a tuned allocator.
- Freeing a long list takes time in proportion to its length. In return, an element of a `list<i64>` would take 24 bytes
  instead of 40, and a collection no second copy of everything.

## Rules that come early

So that no program is written that has to change later:

| # | Rule | When | Who meets it |
|---|---|---|---|
| E1 | The mark `gc` on types that can form a circle, and the effect `gc` | with the switch | nobody in the repository |
| E2 | Holding counts as using, with the limit `crosses` | Task 4c of 1.2, or with a run of `--fix`, but before stage (c) | functions that hold a `ref` without `state` |
| E3 | `ieee32`, `ieee64` reserved; a constant such as `0.0 / 0.0` is an error; `parseF64 "nan"` gives an `Error` | with the switch. The checks need the engine and come later | two tests |
| E4 | `Some (h, h)` is an error, `'h' is given on twice` | Task 3 of 1.2, which accepts it today | nobody |
| E5 | Reserved: `own`, `gc`, `crosses`, `lent`, `unsafe`, `extern`, where each can stand | with the switch | nobody |
| E6 | `process` implies everything except `state` | **in 1.2 now** (R153) | few: a file that uses both |
| E8 | `cd`, `Env.set`, `let export`, `set`, `unset` have `state` beside `env` | **in 1.2** (decided) | scripts that change the folder |

A function that closes its argument cannot say so before `own` exists. Such programs do change later; `--fix` can add
the word. None of this may hold up the switch.

## Stages

| | Part | Needs |
|---|---|---|
| (a) | The early rules, the page on trust | 1.2; the float checks of E3: a new mark in the tree, and the engine |
| (b) | `own`, `mut`, `closed by`, `Buffer`, on today's collected objects | (a) |
| (c) | Threads that copy what crosses, each with a store; locks with written levels that copy in and out | (b), limits on effects |
| (d) | `Buffer` of numbers and bytes in linear memory, lent to threads without a copy; `Atomic` | (c) |
| (e) | Level 1 with counts, and sharing without a copy | (d), and a trial that shows that it pays |
| (f) | The collector for `gc`, for long scripts with many circles | (e) |

After (c), and in any order: `Thread.scope`, computed levels, channels. With 1.3 and the verifier: proofs for floats,
indices and levels, and `old n` in `ensures`. Raw memory waits for native code: only the words `unsafe` and `extern` are
reserved. It will weaken the spec's "`assume` is the only way round a proof", so it needs a decision of its own. If the
trial for (e) fails, all before it stays.

**From the comparison with Rattle:** own types that must be finished are here, as `closed by`. Limits on effects (paths,
hosts, programs) and on imports get a plan of their own after 1.2, on D18; lock levels use it, so it comes first.
Warnings about contracts that promise nothing belong to plan 1.3. What is trusted, and which holes are known, becomes a
page of the documentation, started now.

## What this does not give

- Two correct locked steps with a gap in between are still a mistake in logic. A thread may wait long for a lock. Memory
  and stack can run out, and a list can keep growing.
- After a trap (out of stack, out of memory, the second Ctrl-C) nothing is finished: no closing function runs, and locks
  that were held are broken.
- The checker is trusted. Its rules are argued here, not proven; each refused program here becomes a test.

## What the owner decided

On 24 December 2026 the owner accepted every recommendation below. The alternatives stay here as the reasons.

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
6. **Until stage (e), Isoline's collector runs for all values, also in a program without `gc`. Is that acceptable?** You
   decided that the collector is not the default. Until (e), only the types keep that promise, not yet the running
   program. Recommended: accept it, since the mark and the effect are checked from the beginning, and no program has to
   change later. The alternative is (e) before threads: the largest and riskiest part first, and without a trial that
   could stop it.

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
| Many circles; native code | faster; needs that collector there, too | slower, by how much is not known; the same code |

Ours only needs to look at objects that can lie on a circle, by one bit in the header. The bit is set on every `ref` and
every value of a `gc` type when it is made, and on whatever is made holding an object with the bit. A `ref` needs it
even when it is empty, since it can be filled later, by code that does not know the type. The cost is one more look at
the parts of each new object, in every program.

**It can come last.** Until (e), Isoline's collector frees circles. From (e) on, the collection at the prompt walks
through everything between two commands, when no function runs, and frees circles as well; for that, it also has to run
now and then without a failure. So only a long script that makes many circles needs a second collector; before (f) they
stay until it ends. Trial deletion must not run where counts
were lost: not in the cleanup after a failed check, and at the prompt only after the counts were made anew.

### C. Why levels are enough

Suppose some threads wait in a circle. A thread waits for threads that it started, for a lock, or for a `lazy` that
another one computes. The last, from (e) on, needs no level, even while a lock is held: the body of a `lazy` is pure, so
whoever computes it takes no lock and starts no thread, and waits at most for a `lazy` that is older. This rests on the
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

### E. What stage (e) has to build

- **A pass that finds last uses and releases, on every way out.** The typed tree does not have them. It stands in front
  of the code generator, and is the largest part. Tail calls must release before the call, and a traversal that is left
  early at its exit.
- **Objects in linear memory:** about 700 of the 2,440 lines of `runtime.wat`, nine files with 3,700 lines in
  `src/codegen`, and the inside of `src/runtime/Values.*`. C++ code that holds values gives its counts back, also when a
  call fails.
- **Function values as numbers in a table**, since linear memory cannot hold a reference to code. Tables are not shared.
  So all stores must load the same modules in the same order, at the prompt each command, or a function that crosses
  would be another one.
- **Constants that are copied once.** Usual data segments are written at each start of a module, over what others use.
  Top-level names are copied by code of each module, without running its statements.
- **A heap that survives a trap**, which can come in the middle of `allocate`. Free lists are then built anew from the
  live objects; stage (d) needs this already. A top-level `Buffer` or lock is changed in an order that is right at every
  point, or counts as broken.
- **Tests:** a build that fills freed memory and counts what is left. Today's engine stays for comparison, and until it
  goes, each new feature is written twice.
- Pointers have 4 bytes: at most 4 GiB for a program with all its threads. Native code can decide anew.
