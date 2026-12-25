# The typed tree

## Purpose

The typed tree is the result of checking one `.endo` file. The checker produces it; a code generator
consumes it, such as the WebAssembly one of the Isoline port, and later a verifier. This document is
everything a consumer needs: what the tree contains, what it means when run, and its text form.

- There is one tree per file. It refers to other modules by module and name.
- A tree can be validated and compiled without any other file.
- The tree is desugared. `?`, `?.`, `?|`, pipes, `>>`, placeholders, comprehensions and computation blocks
  do not occur. `match`, loops, `lazy` and `seq` remain.
- Every expression and pattern has a type and a source range.
- It contains no contracts, conditions or value parameters on types. They come in later versions. Each function says
  which clauses are [left out](#unchecked-clauses), and `main` does the same.

Words used below: a *function* is a top-level function or a lambda. `main` is the list of the file's
top-level statements. A tree has the kind `script`, `module` or `session`. What only a `session` has is described
under [Prompt commands](#prompt-commands).

## Types

Types are interned: two types are equal exactly if their ids are.

| Kind | Text form | Parts |
|---|---|---|
| integers | `i8` `i16` `i32` `i64` `u8` `u16` `u32` `u64` | |
| floating point | `f32` `f64` | |
| unlimited integer | `bigint` | |
| other simple types | `bool` `str` `unit` | |
| type variable | `(var n)` | `n` is its number |
| function | `(fun parameter result)` | one parameter, one result; functions are curried |
| list | `(list element)` | |
| option | `(option value)` | |
| result | `(result ok error)` | |
| tuple | `(tuple first second …)` | two or more |
| reference | `(ref value)` | |
| lazy value | `(lazy value)` | |
| sequence | `(seq element)` | |
| named type | `(named "module" "Name" argument…)` | arguments only if the type has parameters |

`parameter`, `result`, `element` and so on are type ids.

**Type variables** are numbered per function: `(var n)` stands for the function's `n`-th generic,
counting from 0. A lambda has no generics of its own; variables in it are those of the top-level
function or value it stands in. A local has one type wherever it is used. A generic local function appears once for
each set of type arguments it is used with. In a type declaration,
`(var n)` is the declaration's `n`-th type parameter.

**Generics** stay generic in the tree. Each generic of a function lists its restrictions:
`comparable`, `ordered`, `functionFree`, written in this order. `(generics)` is no generic,
`(generics ())` one without restrictions, `(generics (comparable) ())` two. Each use of a generic
function or value lists its type arguments, and the consumer decides whether to specialise.

| Restriction | The type |
|---|---|
| `comparable` | contains no function, `ref`, `lazy`, `seq` or opaque type, also not inside another type |
| `ordered` | is itself a number type, `str`, or one of the built-in records `Size`, `TimeSpan` and `DateTime`; no other type is, also not one that contains them. For type variables see below |
| `functionFree` | contains no function |

Every ordered type is also comparable and free of functions. A type variable meets a restriction if its
generic lists it or one that implies it: `ordered` implies both others, and `comparable` implies
`functionFree`.

**Named types** are identified by module and name. Built-in ones such as `Error` have the module
`builtin`. A type declared by a module has as its module the name under which the whole program knows the file, which is not
always the name that an `import` line has: if `Tools/A.endo` imports `Text` from its own folder, the module is
`Tools.Text`. If a module is checked by itself and one of its imports has the same name, its own name is written with `./`
in front, as in `./A`. The last part of a module's name begins with an upper-case letter, because only such files can be
imported. So no module is called `builtin`. A type declared by a script has the module `""`, one
declared by a session the name of [the session](#name-and-exports).

A type declaration is one of these. `parameters` is the number of type parameters.

| Declaration | Text form |
|---|---|
| record | `(record "module" "Name" parameters (field "name" type)…)` |
| union | `(union "module" "Name" parameters (case "Name" (field "name" type)…)…)` |
| type with no visible parts | `(opaque "module" "Name" parameters)` |

Fields and cases are in declaration order. A case has any number of fields; an unnamed field has the
name `""`. The only opaque type of the module `builtin` is `FileHandle`. A disposable type has the clause
`(closedBy target)` after `parameters`, naming the function that closes it. A closing function takes the
resource and returns `unit` or `result<unit, Error>`. It has no generics, so a disposable type has no type
parameters.

The built-in type `Error` is the record `{ code: i64; message: str }`. If a tree uses it, `uses` lists it as a
`record` with 0 type parameters, exactly these fields in this order, and no `closedBy`. Its fields decide how a
script ends; see [Early exit](#expressions).

**Built-in records with rules of their own.** These five types of the module `builtin` are records. If a tree
uses one, `uses` lists it as a `record` with 0 type parameters, exactly these fields in this order, and no
`closedBy`. A type of the same name in another module is an ordinary type.

| Type | Fields | Ordered by |
|---|---|---|
| `Size` | `bytes: i64` | `bytes` |
| `TimeSpan` | `milliseconds: i64` | `milliseconds` |
| `DateTime` | `year: i64`, `month: i64`, `day: i64`, `hour: i64`, `minute: i64`, `second: i64`, `epoch: i64` | `epoch` |
| `FileMode` | `bits: i64` | not ordered |
| `Markdown` | `content: str` | not ordered |

They differ from other records in three ways only:

- The first three are `ordered`. No other record is.
- All five are printed in a way of their own; see [Printing](#meaning).
- Only built-in functions make a `DateTime`. A tree has no `record` and no `updateRecord` of this type. So the
  other fields always agree with `epoch`, which is the number of seconds since 1970-01-01 00:00:00 UTC, without
  leap seconds. Reading its fields and matching on them is allowed.

## Names

Every name is resolved to one of these.

| Name | Text form as a target | Identified by |
|---|---|---|
| local | `(local n)` | a number unique in its function |
| top-level binding | `(topLevel n)` | a number unique in the file |
| import | `(import "module" "name")` | module and name |
| built-in | `(builtin "name")` | its name in the built-in catalogue, or `force` or `args` |

Parameters are locals. A local that the checker invents, such as one from `?`, has the name `""`. Local numbers are unique within a top-level function, or within `main`,
including all lambdas inside it, so a lambda refers to a captured local by the number it has outside.

A top-level binding is a function or a value. It is a function if its definition has parameters, or if it has
none and its whole right side is a `fun`, whose parameters then count; otherwise it is a value. It is immutable
or mutable; only values can be mutable. A binding marked `private` is not exported. A binding also has
`outlivesCommand`, which only a session can have; see [Name and exports](#name-and-exports). A binding of an inline module is a
top-level binding named `Module.name`.
In a tree of kind `module`, each name but the empty one occurs once among the top-level bindings, private ones
included, so an import always means one binding. In a script or session, a later binding can have the name of an earlier one; a program
then means the later one, and each keeps its number. The validator does not check this.

### Declarations

| Declaration | Text form | Child |
|---|---|---|
| function | `(function n "name" [private] [outlivesCommand] (type t) (arity a) (generics …) (params (local "name" type)…) (captures) [(group k)] (notChecked "kind"…)` | body |
| value | `(value n "name" [mutable] [private] [outlivesCommand] (type t) (generics …))` | none |

Words in brackets are written only if they apply. `(type t)` of a function is its curried type.
`(arity a)` is the number of parameters. A top-level function captures nothing.

**Reference order.** Functions and values share one numbering in declaration order. A function refers only to
bindings with a lower number, to itself, and to functions of its own recursive group (`let rec … and …`). In
`main`, a function is used only after every value with a lower number is initialised. So no function can read a
value before its `initTopLevel` has run.

The functions of one group have consecutive numbers. A function of a group of two or more has `(group k)`,
where `k` is the number of the group's first function; other functions do not have it.

### Imports and built-ins

The tree lists under `uses` every imported or built-in function and type and every built-in command it uses, so
that it needs no other file.

| Entry | Text form |
|---|---|
| imported module | `(module "name")` |
| type | a type declaration as above, with module, name, fields, cases and closing function |
| built-in function or value | `(builtin "name" (type t) (arity a) (generics …) [(marks kind…)])` |
| imported function or value | `(import "module" "name" [mutable] (type t) (arity a) (generics …))`; `mutable` only as described under [Imports from earlier sessions](#imports-from-earlier-sessions) |
| built-in command | `(command "name")`, one entry for each name that a `builtinCommand` in the tree has |

`arity` is the number of parameters; a value has arity 0. `(marks …)` lists the kinds of
[marks](#marks) that a call of the built-in carries, and is left out if there are none. There is one
`module` entry for each `import` line of the file, in the order of those lines, whether or not anything
from it is used.

On an expression the clause is written `(marks (number kind)…)`, giving each mark's number; in `uses` it is
`(marks kind…)`, without numbers. In both, the kinds stand in the order of the table under [Marks](#marks).

A closing function must be listed if a `cleanup` in the file names it, or if it is a built-in or import that
closes a type declared in this file. For other types under `uses` it need not be listed. A closing function has
no marks.

`force` and `args` belong to the language and are not in the built-in catalogue. A consumer knows them without
it. `force` is a function of type `lazy<'a> -> 'a` with arity 1 and one generic without restrictions. `args` is
a value of type `list<str>` with arity 0 and no generics. Neither has marks. A tree that uses them lists them
under `uses` like any other built-in.

Built-in commands and built-in functions are separate lists of the catalogue. A command is never the target of a
call, and `(builtin "name")` never names a command.

The built-in catalogue may limit a generic of a built-in to `integer` or to `number`. The tree does not carry
that limit: the generic is listed under `uses` without it. The type argument for such a generic is always a
concrete type, never a type variable, wherever type arguments stand: in `callDirect`, in `partial` and in
`builtin` as a value.

| Limit | The type argument is one of |
|---|---|
| `integer` | `i8` `i16` `i32` `i64` `u8` `u16` `u32` `u64` |
| `number` | these, `f32`, `f64` and `bigint` |

The producer of the tree guarantees this. Validating a tree does not check it, because the limit is not in the
tree.

### The library

The functions of the built-in catalogue are of two sorts: native ones, which the consumer implements, and ones
written in Endo, in the library files `Prelude.endo` and `Seq.endo`. A program does not see the difference. It
refers to both as `(builtin "name")`, and its `uses` lists a library function with its full signature, exactly
like a native one. The entry of a library function never has marks: the places in its body that need a proof have
their marks in the library tree. The library files are not imports: they have no `module` entry.

Each library file becomes one tree of kind `module` with the file's name. These trees come with the compiler.
The name of a function in the catalogue follows from its library tree:

| Library file | Name in the catalogue | Examples |
|---|---|---|
| `Prelude.endo` | the name of the top-level binding | `map`; `Option.map` for `map` in the inline module `Option` |
| any other | the file name without `.endo`, a `.`, and the name of the top-level binding | `Seq.take` for `take` in `Seq.endo` |

Inside a library tree, a function of the same file is `(topLevel n)`, and every other one is
`(builtin "name")`. A `private` function of a library file is no built-in: it is not in the catalogue, and no
other file can name it.

`Prelude.endo` uses only native functions and its own. `Seq.endo` uses only native functions, its own and those
of `Prelude.endo`. No library file has a top-level value, so none needs initialising.

A consumer may replace a library function by a faster one if the results are the same, and if it calls the
functions passed to it in the same order and equally often.

### Order of execution

`main` holds the top-level statements, which all have type `unit`. It has its own
[`notChecked`](#unchecked-clauses) list and a clause `(cleanup (n target)…)`, always written after it, with `n`
a binding number and `target` the closing function: the top-level bindings that `let use` closes, in binding
order. They are closed in reverse when the script ends, by any way in which cleanup runs; a binding that never
got its value is not closed. Modules have none. `let use _` is a private value with an empty name, since it needs
a number to be closed by. So an empty name may occur several times.

`(initTopLevel …)` stands where a value gets its value, in modules
too; there is exactly one for each value, and none for a function. Imported modules initialise once,
dependencies first, otherwise in the order of the import lines. `initTopLevel` does not stand in a loop,
which includes the condition of a `while`, nor in a lambda, `lazy` or `seq`. It may stand in the arm of a
`match`.

## Functions and calls

A function or lambda has its parameter count as written, and lists its captured locals.
In `let h x = fun y -> …` the function has one parameter, `x`; only in `let h = fun x -> …`, which has none
of its own, do the lambda's parameters count.

| Node | Text form before the children | Children | Meaning |
|---|---|---|---|
| `callDirect` | `(callDirect target type @range [tail] [(marks …)] (typeArgs type…)` | the arguments | a known function, exactly as many arguments as its definition has parameters |
| `partial` | `(partial target type @range (typeArgs type…)` | one or more arguments, fewer than the arity | a known function, fewer arguments; runs nothing |
| `callIndirect` | `(callIndirect type @range [tail]` | the function value, then one or more arguments | generated code compares the number of arguments with the function's parameter count |

`target` is `(topLevel n)`, `(import …)` or `(builtin …)`. `(typeArgs …)` has one type for each generic
of the target. Applying the result of a call to further arguments is `callIndirect` around
`callDirect`.

A built-in with marks occurs only as the target of `callDirect`. Where the source uses one as a value or
applies it partially, the tree has a lambda that calls it directly.

**Tail calls.** `callDirect` and `callIndirect` carry `tail` if the call's result is the function's
result and nothing remains to be done. A call is no tail call inside a scope with cleanup (a `block`
whose `cleanup` is not empty), or in the body of `tryWith` or `tryFinally`; in a handler of `tryWith` it
can be one. A call in `main` or in a `seq` body is no tail call.

`letRec` binds a group of lambdas that may use each other, for recursion inside functions.

## Expressions

Every expression is written as

```
(kind payload type @range [tail] [(marks …)] [clauses…] children…)
```

`payload` is what the table lists after the kind; most kinds have none. `tail` and `marks` are written
only where they apply. The other clauses of a kind are always written, also when empty.

Some nodes stand for something that the source leaves out. The `()` of a missing `else` has the range of its
`if`, and the step 1 of a `for` over `a..b` has the range of `a..b`. An `elif` is an `if` as the third child of
the `if` before it, and its range starts at the word `elif`.

Nodes made from one literal share its range. In `$"…"`, each `concat` and each string for a part of the text has
the range of the whole literal, and `toText` that of the expression in the braces. In `5MB`, the call and its
number have the range of the literal.

The call that a `|>` makes has the range of what stands behind the `|>`, so it does not cover its first argument.

In the table, `n` is a local or binding number and `t` stands for `type @range`. "Marks" lists the marks
a node of this kind can have; see [Marks](#marks). Calls are in the table above.

| Kind | Form before the children | Children, in order | Marks | Type and notes |
|---|---|---|---|---|
| `int` | `(int value t` | none | | an integer type or `bigint` |
| `float` | `(float value t` | none | | `f32` or `f64` |
| `string` | `(string "value" t` | none | | `str` |
| `bool` | `(bool value t` | none | | `bool`; `value` is `true` or `false` |
| `unit` | `(unit t` | none | | `unit` |
| `local` | `(local n t` | none | | the local's value |
| `topLevel` | `(topLevel n t (typeArgs type…)` | none | | the binding's value |
| `import` | `(import "module" "name" t (typeArgs type…)` | none | | the value of an imported function or value |
| `builtin` | `(builtin "name" t (typeArgs type…)` | none | | a built-in as a value |
| `lambda` | `(lambda t (params (local "name" type)…) (captures n…) (notChecked "kind"…)` | body | | its curried function type |
| `letRec` | `(letRec t` | one or more `(rec n "name"`, each with one child, a `lambda` | | `unit`; a statement in a `block` |
| `arith` | `(arith op t` | left, right | by operator and type | `op` is `add`, `sub`, `mul`, `div`, `mod` or `pow`; both operands and the result have one number type |
| `negate` | `(negate t` | operand | `overflow` | a number type |
| `compare` | `(compare op t` | left, right | | `bool`; `op` is `eq`, `ne`, `lt`, `le`, `gt` or `ge`; both operands have one type, which is `comparable` for `eq` and `ne` and `ordered` for the others |
| `and` | `(and t` | left, right | | `bool` |
| `or` | `(or t` | left, right | | `bool` |
| `not` | `(not t` | operand | | `bool` |
| `convert` | `(convert t` | operand | `narrowing` | the number type converted to |
| `index` | `(index t` | list, index | `index` | the element type; the index is an `i64` counting from 0 |
| `block` | `(block t (cleanup (n target)…)` | one or more; the last is the block's value | | the type of the last child; all others have type `unit` |
| `let` | `(let n "name" [mutable] t` | the value | | `unit`; a statement in a `block` |
| `initTopLevel` | `(initTopLevel n t` | the value | | `unit` |
| `assign` | `(assign target t` | the new value | | `unit`; `target` is `(local n)` or `(topLevel n)` of a mutable one, or a [mutable import](#imports-from-earlier-sessions) |
| `newRef` | `(newRef t` | the value | | a `ref` |
| `readRef` | `(readRef t` | the ref | | the type in the `ref` |
| `writeRef` | `(writeRef t` | the ref, the value | | `unit` |
| `if` | `(if t` | condition, then, else | | the type of both branches; `else` is always there |
| `match` | `(match t` | the value matched, then one or more arms | | the type of all arm bodies |
| `while` | `(while t` | condition, body | | `unit` |
| `forList` | `(forList n "name" t` | the list, body | | `unit`; `n` is bound to each element |
| `forRange` | `(forRange n "name" t` | start, step, end, body | | `unit`; start, step, end and `n` have one integer type; step is always there |
| `forSeq` | `(forSeq n "name" t` | the sequence, body | | `unit`; `n` is bound to each element |
| `break` | `(break t` | none | | leaves the innermost loop |
| `continue` | `(continue t` | none | | starts the next iteration of the innermost loop |
| `tuple` | `(tuple t` | two or more elements | | a tuple |
| `list` | `(list t` | any number of elements | | a `list`; a literal |
| `record` | `(record ("field"…) t` | one value for each name, in the order written | | a record type; every field is named once |
| `updateRecord` | `(updateRecord ("field"…) t` | the record copied, then one value for each name | | the record's type |
| `case` | `(case "Name" t` | one for each field of the case | | builds union cases, `Some`, `None`, `Ok`, `Error` and `::` (head, tail) |
| `field` | `(field "name" t` | the record or union value | | the field's type; on a union only a field that every case has |
| `lazy` | `(lazy t (captures n…)` | body | | a `lazy` |
| `seq` | `(seq t (captures n…)` | body, of type `unit` | | a `seq` |
| `yield` | `(yield t` | the element | | `unit` |
| `yieldAll` | `(yieldAll t` | a `seq` or `list` of elements | | `unit` |
| `tryWith` | `(tryWith k t (catches type)` | body, then one or more arms | | the type of the body and all arm bodies; `k` numbers the `tryWith`; `type` is the `option` or `result` type it catches |
| `tryFinally` | `(tryFinally t` | body, finally | | the body's type; `finally` is `unit` |
| `exitWith` | `(exitWith where t` | the `Error` or `None` value | | `where` is `(try k)` or `function` |
| `unreachable` | `(unreachable t` | none | `unreachable` | any type |
| `command` | `(command mode t` | any number of `set`, at most one `input`, one or more stages | | see [Commands](#commands) |

`break`, `continue`, `exitWith` and `unreachable` produce no value. Each has the type that its position
requires.

An arm is `(arm` with these children: a pattern, then `(guard` with one `bool` expression if there is a
guard, then the body.

**Scopes.**

- `let` is a statement inside a `block`: it binds a local for the rest of that block and has no body of
  its own.
- `block` lists what to close at its end as pairs of local and closing function, in binding order; they
  are closed in reverse, and a local that an early exit skipped is not closed. A listed local is bound by
  a `let` in that block, or by the pattern of the arm whose body the block is.
- A lambda lists every local it uses from outside, also one that only a lambda inside it uses. `lazy` and
  `seq` list the same for their body, which runs later. A captured local is never `mutable`. In a `letRec`, the
  captures of a lambda include the lambda itself and the others of its group, if it uses them.
- A `lazy` or `seq` body is left only at its end: no `break`, `continue` or `exitWith` crosses it.
- `break` and `continue` run the cleanup and `finally` parts they pass, like `exitWith`.
- No `break`, `continue` or `exitWith` leaves a `finally` part; in one they may only have targets inside it.

**Early exit.** Each `tryWith` has a number unique in its function. `exitWith` leaves with an `Error` or `None`
to a named target: `(try n)` or `function`, through all cleanup in between. With `function`, the value has the
function's result type and becomes its result. In `main` the value may have any `option` or `result` type; the
program first runs cleanup, then prints to standard error, and then ends. The value decides what it prints and its
exit code. In a session it only decides [how the command fails](#how-a-prompt-command-ends).

| The value | Printed to standard error | Exit code |
|---|---|---|
| `Error` with the built-in record `Error` in it | the file name, line and column of the start of the `exitWith`, and the `message`, as in `add.endo:2:1: 'git' failed with exit code 128` | its `code`; 1 if that is 0, and 255 if it is below 0 or above 255 |
| any other `Error` | its content | 1 |
| `None` | nothing | 1 |

With `(try n)`, the value has exactly the type in the `catches` clause of that `tryWith`, and the arms' patterns match that
type. So options and results cannot be mixed in one body; where only the `Ok` type of a value differs, the
checker rebuilds it. The arms cover every `Error` or `None` that can arrive; an `Ok` or `Some` never does. A
lambda is a function of its own: no exit crosses it. A handler's own exits go past its `tryWith`. A handler
never sees errors from inside called functions.

**Sequences.** `yield` and `yieldAll` may stand only in these places: as the body of the `seq`, as a child of a
`block` (also the last), as a branch of `if`, as the body of an arm of `match`, or as the body of a loop, with
nothing but these kinds between them and the `seq`. So they do not stand in an operand, argument, condition or
guard, in the value of a `let`, under `tryWith` or `tryFinally`, or in a `block` whose `cleanup` is not empty.
The body is pure, so whether a second traversal runs it again is open.

### What the surface language turns into

| Source | In the tree |
|---|---|
| `+` on `str` | a call of the built-in `concat` |
| `$"…"` | calls of the built-ins `concat` and `toText`, see below |
| `@` | a call of `append` |
| `[a..b]` | a call of `range`, `range a b` |
| `[a..s..b]` | a call of `rangeStep` with first, distance and last, `rangeStep a s b` |
| `['a'..'e']` | a call of `charRange` with two arguments of type `str`, `charRange "a" "e"` |
| `5MB`, `1.5h` | calls of `Size.fromBytes` and `TimeSpan.fromMilliseconds` with the computed whole number |
| `let export X = e` | a binding followed by a call of `Env.set`; a value that is no `str` goes through `toText` |
| `X <- e` for a `let export mut X` | the `assign`, followed by the same call of `Env.set`, wherever it stands |
| a property `x` | one or two top-level functions: `x` for its `get`, `x.set` for its `set` |
| a binding in an inline module | a top-level binding named `Module.name` |
| `force` | a call of the built-in `force` |
| `args` | the built-in value `args`, of type `list<str>` |
| `& …` | one or more `command` nodes, see [Commands](#commands) |

`$"…"` becomes nested calls of `concat`, which takes two arguments, nested to the left over its text parts
and `toText` of each hole. A hole of type `str` is used directly, empty text parts are left out, and a single
part stands alone; with no part at all it is the empty string. With `n: i64` and `s: str`, `$"{n} {s}"` is
`concat (concat (toText n) " ") s`.

How the words, function stages and statements of `& …` are translated is in the
[design of the commands](../superpowers/specs/2026-12-23-commands-in-the-typed-tree.md#words).

## Commands

A `command` runs programs and built-in commands connected by pipes, and waits for them. A program or built-in
command in it is a *stage*. No generated code runs while a `command` runs: its operands are evaluated before it,
and functions of the program are called after it. A `command` has no marks, and none of its failures is a failed
check.

| `mode` | Type of the node | Output of the last stage |
|---|---|---|
| `print` | `result<unit, Error>` | goes to the standard output of Endo |
| `capture` | `result<str, Error>` | becomes the value in `Ok` |

`Error` is the built-in record. The parts of a `command` have a range but no type. Their expressions are the
*operands* of the `command`.

| Part | Form before the children | Children, in order | Meaning |
|---|---|---|---|
| variable | `(set "NAME" @range` | one `str` | a variable for the external programs of this `command` |
| input | `(input @range` | one `str` | what the first stage reads |
| external program | `(program @range` | the name (a `str`), any number of arguments, any number of redirects | a stage that runs a file, given by name or path |
| built-in command | `(builtinCommand "name" @range` | any number of arguments, any number of redirects | a stage that runs a command of the built-in catalogue. Arguments that are a call of [`Command.data` or `Command.dataWords`](#built-ins-for-commands) are never options |
| pattern | `(pattern @range` | one `str` | an argument for each file that matches, see [File name patterns](#file-name-patterns) |
| redirect | `(redirect kind @range` | one `str`, or none for `errorsToOutput` and [`outputToErrors`](#built-ins-and-commands-of-the-prompt) | see [Redirects](#redirects) |

- An argument is a `pattern` or an expression. An expression of type `str` is exactly one argument, also if it is
  empty. One of type `list<str>` is one argument for each element, so possibly none. No other type is allowed.
- A `pattern` stands only among the arguments.
- The name in a `set` matches `[A-Za-z_][A-Za-z0-9_]*` and occurs once in its `command`.
- No `command` stands in the body of a `lazy` or `seq`, or in the top-level code of a module. In a lambda inside of
  these it can stand.

The producer of the tree guarantees two more rules, which validating a tree does not check: the name of a
`builtinCommand` is a command of the catalogue, and a `command` with a `set` has a `program` or the built-in
command `timeout` as a stage.

**Ranges.** A `command` ranges from the `&` to the end of its last stage, without parentheses around it. If a
function stage divides a pipeline, each further `command` ranges from its first stage to its last. A `set` ranges
over `NAME = value`, a `redirect` from its operator to its target, and an `input` over the function stage in front
of it. The call of `Command.endLine` in an `input` has the range of that function stage too. Source such as `&> f`
becomes two redirects with the same range.

### What running a command does

| Step | Action | If it fails |
|---|---|---|
| 1 | Evaluate all operands in the order listed. | as for the operands of any expression |
| 2 | Write out what `print` and `println` have buffered. | |
| 3 | Expand all patterns, in the order listed. | Nothing starts. The result is the `Error` of the first pattern that fails, with code 1. |
| 4 | Look for the code point 0 in all arguments, names of programs, values of `set` and targets of redirects. If there is none, find the files of all external programs, as the built-in command `which` does. If a `set` names `PATH`, its value is searched. | Nothing starts. If the code point 0 occurs, the result is an `Error` with code 126, and no program is searched. Otherwise it is the `Error` of the last program that fails here: with code 127 if it is not found, and with code 126 if the file exists but may not be executed. A file whose name ends with `.endo` needs no permission to be executed. |
| 5 | Open the files of all redirects, in the order listed. | Nothing starts. The result is the `Error` of the first file that cannot be opened, with code 126. Files opened before stay as they are, possibly emptied. |
| 6 | Connect the stages and start all of them. They run at the same time. | A stage that cannot start has failed with code 126. The others run on. |
| 7 | Wait until every stage has ended. For `capture`, also read the output to its end. | |
| 8 | Handle Ctrl-C, see [below](#ctrl-c-while-a-command-runs). | |
| 9 | Build the result, see [Failure of a command](#failure-of-a-command). | |

- **Where stages run.** A `program` is a process of its own. A `builtinCommand` belongs to Endo and runs beside the
  other stages, at the same time; the consumer may use a thread or a process of its own for it. It does not wait for the whole output of the stage before it, unless its task needs that, as
  for `sort`.
- **Pipes** connect the output of each stage to the input of the next. They carry bytes, unchanged and not decoded.
  Each has a limited buffer, and a stage that writes to a full one waits.
- **Input.** The first stage reads the `input`, written as UTF-8, if there is one, otherwise the standard input of
  Endo. If the stage stops reading, the rest of the `input` is dropped without an error.
- **Errors.** What the stages write to their standard error goes to the standard error of Endo, also with
  `capture`.
- **Variables** are added to the inherited environment of every `program`, and of the program that the built-in
  command `timeout` starts. Other built-in commands do not see them. The names of two `set` may differ only in
  case; on Windows the last of them counts. Endo's own environment does not change.
- **Arguments** reach a stage exactly as they are. None can contain the code point 0; see step 4.
- **Endo scripts.** A `program` whose file name ends with `.endo` runs as `endo file arguments`, in a process of
  its own.
- **Processes left behind.** A program may leave processes behind. Endo does not wait for them, except that
  `capture` reads until all of them have closed the output.
- **`cd`** as a `builtinCommand` changes the working directory of the running Endo process, for everything after
  it. It is always the only stage of its `command`; the producer of the tree guarantees this too.
- **`read`** as a `builtinCommand` passes on one line of its input and takes no more than this line, so the next
  `read` gets the next one.

### File name patterns

- `/` separates directories on every system.
- `*`, `?` and `[…]` work in every part of the path and do not match a `.` at the start of a name. `**` matches any
  number of directories and follows no symbolic links. It does not match a directory whose name starts with `.`; to
  reach into one, a pattern needs a part for it that starts with an ordinary `.`. `\` makes the next character ordinary.
- Only a part of the path that is exactly `**` matches directories in directories. A part of three stars or more means
  the same as `*`.
- `[!…]` matches every character that is not in the set, and `[^…]` means the same. A `]` directly behind `[` or `[!` belongs to the set. A
  `[` without a `]` that closes it is an ordinary character. A range such as `[a-z]` goes by code point on every
  system.
- A pattern is not valid if it has a reversed range such as `[9-0]`, or, on Windows, a drive behind the first part,
  as in `a/D:/*`.
- A pattern that contains the code point 0 matches nothing.
- The arguments are the paths that match, each once, sorted by bytes. Names that are not UTF-8 reach the stage
  unchanged. A match that starts with `-` is passed as `./` followed by the match.
- A pattern fails if it is not valid, if it matches nothing, or if a directory that it has to search cannot be
  read. On Windows, `\` in front of `*` makes it ordinary too, so `src\*.c` matches nothing; the message then says
  to write `/`.

### Redirects

| `kind` | Meaning |
|---|---|
| `input` | reads from the file |
| `output` | output into the file, which is emptied first |
| `appendOutput` | output to the end of the file |
| `errors` | standard error into the file, which is emptied first |
| `appendErrors` | standard error to the end of the file |
| `errorsToOutput` | standard error to where the output goes at this point |

The redirects of a stage apply in the order listed, on top of the pipes. So `output` followed by `errorsToOutput`
sends both into the file, and `errorsToOutput` followed by `output` sends the errors to where the output went
before. A redirect wins over a pipe and over the `input` of the `command`: if the output of a stage goes into a
file, the next stage reads empty input.

Opening a named pipe waits for its other side, which cannot be a stage of the same `command`, since all files are
opened before anything starts. Ctrl-C ends the waiting.

### Failure of a command

If step 3, 4 or 5 fails, the table of the steps says what the result is. If all stages were started and none has
failed, `print` gives `Ok ()`, and `capture` gives what is described under [Captured output](#captured-output).
Otherwise the result is the `Error` of the last failed stage in the order of the pipeline, whichever ended first.
The messages below are examples; their wording is not fixed.

| What happens | `code` | Example of a `message` |
|---|---|---|
| a pattern fails | 1 | `no file matches '*.tmp'` |
| a stage ends with exit code 0 | not failed | |
| a stage ends with another exit code | that code, on Windows as a number without a sign, such as 3221225786 | `'git' failed with exit code 128` |
| a stage is ended by signal *n* | 128 + *n* | `'git' was ended by signal 15` |
| a program is not found | 127 | `'gti' was not found` |
| the file of a program may not be executed, the code point 0 occurs where step 4 looks for it, the file of a redirect cannot be opened, or a stage cannot start | 126 | `cannot open 'out.txt': permission denied` |
| a built-in command cannot write its output, except in the cases below | its exit code, or 1 if that is 0 | `'cat' could not write its output` |
| a stage ends because the next one stopped reading | not failed | |

A stage has ended because the next one stopped reading, and so has not failed, if it is not the last, its output or
its errors still go into the pipe after its redirects, and one of these is true:

- It is a built-in command whose writing failed because the pipe was closed.
- On Unix, signal 13 (`SIGPIPE`) ended it, or its exit code is 141. Programs are started with the default action
  for `SIGPIPE`.
- On Windows, the next stage ended before it, whatever its exit code.

With `print`, a built-in command as the last stage has not failed either if its writing failed because nobody reads
the standard output of Endo any more. A built-in command that cannot write for any other reason, such as a full
disk, has failed.

### Captured output

If no stage has failed, `capture` gives:

1. If the output is not valid UTF-8, an `Error` with code 1, whose message gives the position of the first wrong
   byte.
2. Otherwise `Ok` with the output, without one line break at its end, `\n` or `\r\n`, if it has one.

If a stage has failed, the output is dropped. If the output is larger than a `str` can be, or than the memory
allows, all stages are ended and the program ends as when memory runs out.

### Ctrl-C while a command runs

A script started from a terminal, its programs and Endo itself stay in one process group, so Ctrl-C reaches all of
them. While a `command` runs:

1. Endo only notes the Ctrl-C and goes on waiting. Built-in commands stop soon, with exit code 130.
2. When all stages have ended, Ctrl-C stops the script if a stage was ended by it: by signal 2, with exit code 130,
   or on Windows with exit code `0xC000013A`.
3. Otherwise, if the `command` has an external program, the programs handled it themselves. The note is deleted, and the result is built as usual.
   Only built-in commands: Ctrl-C always stops the script, also if they ended with 0 before they noticed it.
4. If all stages have ended and `capture` still waits because a process left behind holds the output open, a Ctrl-C
   ends the waiting and stops the script. Rule 3 does not apply then.

Stopping the script works as described under [Stopping](#meaning), with exit code 130. A `command` in a cleanup
part starts normally after a Ctrl-C. A further Ctrl-C while it runs counts as one during cleanup.

### Built-ins for commands

These are functions of the built-in catalogue, called by `callDirect`. Each has the type `str -> str`, arity 1, no
generics and no marks; only `Command.dataWords` has the type `list<str> -> list<str>`. No program can name the last two.

| Built-in | Meaning |
|---|---|
| `Command.quote` | Puts `\` in front of each `*`, `?`, `[`, `]` and `\`, so that a `pattern` matches the text itself. |
| `Command.home` | The home directory of the user with that name. `""` is the current user, whose directory is the value of the variable `HOME`, on Windows, if that is not set, of `USERPROFILE`. If there is none, the result is `~` followed by the name. |
| `Command.endLine` | Adds a line feed, unless the text is empty or ends with one. |
| `Command.data` | The text itself. The producer puts the call directly into an argument of a `builtinCommand` that starts with something computed, and nowhere else. To the command, this argument is data: never an option, a `--`, or a `-` for the standard input. |
| `Command.dataWords` | The list itself. The same for each element of a list that the producer made of a `$NAME` or `$(command)`. A list that the program writes as `...list` has no such call, so its elements can be options. |

### Example of a command

The file `add.endo`:

<!-- endo-no-check -->
```endo
uses process
& git add --verbose *.cpp
```

As a statement, the command stands in a `match` that leaves with its `Error`:

```
(tree 3 "add.endo" script
  (types
    (0 unit)
    (1 (named "builtin" "Error"))
    (2 (result 0 1))
    (3 str)
    (4 i64))
  (uses
    (record "builtin" "Error" 0
      (field "code" 4)
      (field "message" 3)))
  (main (notChecked) (cleanup)
    (match 0 @2:1-2:26
      (command print 2 @2:1-2:26
        (program @2:3-2:26
          (string "git" 3 @2:3-2:6)
          (string "add" 3 @2:7-2:10)
          (string "--verbose" 3 @2:11-2:20)
          (pattern @2:21-2:26
            (string "*.cpp" 3 @2:21-2:26))))
      (arm
        (case "Ok" 2 @2:1-2:26
          (bind 0 "" 0 @2:1-2:26))
        (local 0 0 @2:1-2:26))
      (arm
        (case "Error" 2 @2:1-2:26
          (bind 1 "" 1 @2:1-2:26))
        (exitWith function 0 @2:1-2:26
          (case "Error" 2 @2:1-2:26
            (local 1 1 @2:1-2:26)))))))
```

## Prompt commands

A tree of kind `session` is a command typed at the prompt, or a file that runs in the prompt's session, such as
`init.endo`. Everything above holds for it too. This section says what is different. A line with `&&`, `||` or `;` at
its top level is several trees, which the consumer runs one by one.

### Name and exports

```
(tree 4 "file name" session "session:17"
```

- The string after `session` is the name of the session tree. It is `session:` and at least one more character. No
  other tree of the same prompt ever has it, also not another run of the same file. The names of modules and of
  bindings contain no `:`, so it is no module name. It never appears in output.
- The file name of a typed command is `""`. Messages about it then start without a place.
- Types that the tree declares have the name of the tree as their module. All of them are exported.
- The bindings with `outlivesCommand` keep their values when the command has ended, and are exported unless they are
  `private`. All other bindings end with the command.
- What outlives the command uses only what does so too: the body of such a function, the `initTopLevel` of such a
  value, the value of an `assign` to such a variable or to an import, the `cleanup` entry of such a resource, and the
  function given to `Prompt.setFunction` refer to no binding of the tree without `outlivesCommand`.
- The function in the `closedBy` of a type that the tree declares is exported: it has `outlivesCommand` and is not
  `private`. If the source says `private`, the producer leaves the word out.
- An export has the name of its binding. If several exported bindings have the same name, the first is `x`, the second
  `x:2`, the third `x:3`, in the order of their numbers. So each can be imported, also if a later one never got its
  value.

### Imports from earlier sessions

- A session refers to what an earlier one exports as to an import: `(import "session:16" "x")`, and
  `(named "session:16" "Point")` for a type. It lists them under `uses`. There is no `module` entry for a session.
- `mutable` in the entry of an imported value says that it can be assigned to:
  `(import "session:16" "x" mutable (type 0) (arity 0) (generics))`. Then `(import "session:16" "x")` can be the
  target of `assign`, and every function that uses `x` sees the new value. An entry for anything but a value of a
  session has no `mutable`.
- A module is read and initialised once for the whole prompt. If its file changes later, the producer keeps the
  version that it has read, so its types stay equal. There is a `module` entry for each `import` line all the same; the
  consumer skips a module that it has. An import can also be from a module that only an earlier session has an entry
  for.
- The producer imports only what [counts](#what-counts-after-a-command). Validating a tree does not check it.

### What counts after a command

After each tree the consumer tells the producer which exported bindings count, by their numbers, however the command
ended:

- A value counts if its `initTopLevel` has run.
- A function counts if every value with a lower number has its value, whether or not it is exported.
- Types always count, unless the tree could not be run at all; then nothing counts.

The producer decides which names are visible. After a failure, the prompt and `init.endo` keep what counts. A
directory config keeps nothing.

### Resources that outlive the command

An entry `(n target)` in the `cleanup` of `main` whose binding has `outlivesCommand` is not closed when the command
ends. The consumer compiles these entries to a function of its own, which the module exports. It closes, in reverse
order, those that have their value. The shell runs it once: when it ends, when the directory is left whose config the
tree was, or at once if a config failed. If it closes what several sessions left open, the latest session comes first.
It runs as cleanup under the rules of [Stopping](#meaning). All other entries
are closed at the end of the command, as in a script.

### How a prompt command ends

| The command | Shell | Exit code |
|---|---|---|
| runs to its end | goes on | 0 |
| is left by an `exitWith` with `function` in `main` | goes on | as in a script, see [Early exit](#expressions) |
| stops because a check failed | goes on | 1 |
| is stopped by Ctrl-C | goes on | 130 |
| is stopped without cleanup, as when memory runs out | goes on | 1 |
| calls the built-in `exit` | ends | the one given |

In all cases but the fifth, cleanup runs first. After an `exitWith` the program prints nothing: the consumer gets the
text that a script would have printed. So `false` and `exit 1` end differently.

If Ctrl-Z stops the programs of a `command`, they become a stopped job. The result of the `command` is an `Error` with
code 148 and a message that names the job. It is a failure like any other: a `match` can handle it, and as a statement
it ends the tree. After `;` the next tree runs.

### Built-ins and commands of the prompt

These occur only in sessions, which validating a tree checks. The built-ins are for the producer alone: no program can
name them, also not at the prompt. The catalogue marks them so. That keeps `Prompt.set` and `Prompt.get` sound, whose
types do not say what a property holds: the checker writes each call from the table of properties.

| In the tree | Type | Meaning |
|---|---|---|
| built-in `Prompt.show` | `'a -> unit`, arity 1 | Shows the value of a bare expression. How it looks is up to the consumer, for example a list of records as a table. The fallback is the text that `println` prints, except that a string at the top is quoted and escaped as inside other values. `()` shows nothing. A function, `lazy` or `seq` shows as `<function>`, `<lazy>` or `<seq>`, and is not run. |
| built-in `Prompt.lastExitCode` | `i64`, arity 0 | `$?`: the exit code of the last tree that ran, by the table above; 0 before the first. A tree that `&&` or `||` skips changes nothing. Each tree of a line sees the code of the one that ran before it. The value does not change while a tree runs. |
| built-in `Prompt.set` | `str -> 'a -> unit`, arity 2 | Sets a property of the shell to a plain value. |
| built-in `Prompt.setFunction` | `str -> (unit -> str) -> unit`, arity 2 | Sets a property that the shell asks for each time it needs it. |
| built-in `Prompt.get` | `str -> 'a`, arity 1 | The value of a property. |
| built-in `Prompt.words` | `str -> list<str>`, arity 1 | Divides a text at blanks, tabs and line breaks; no word is empty. |
| built-in `Prompt.expand` | `str -> result<list<str>, Error>`, arity 1 | The paths that match a pattern, or the `Error`, by the rules for [file name patterns](#file-name-patterns). |
| commands `.`, `bg`, `bind`, `dirconfig`, `fg`, `history`, `jobs`, `source`, `source-env`, `unset`, `wait` | | `builtinCommand` stages. The catalogue marks them as commands of the prompt, and says which are always the only stage of their `command`; the producer guarantees that. |

No other built-in has a name that starts with `Prompt.`. None of these has marks. The first argument of `Prompt.set`,
`Prompt.setFunction` and `Prompt.get` is a `string` node with the name of the property, such as `Prompt.indicator`. One
table of the catalogue lists the properties, with the type of each and which built-in sets it.

A command of the prompt has an effect only once the other stages and the files of its redirects are ready. In a
function that the shell calls, such as one given to `Prompt.setFunction`, `jobs` shows the jobs of the prompt; the
others that would change the shell are the `Error` of a stage that could not start.

**Background.** `(command print background t` is a `command` with `&` at its end. `background` stands after the mode,
only with `print`, and only in the `main` of a session, not in a lambda, `lazy` or `seq` there. It is a single
`command`: a pipeline with a function stage cannot run in the background, and the checker refuses it. Steps 1 to 6 of
[What running a command does](#what-running-a-command-does) are the same; then the program goes on, and the stages
become a job of the shell. The result is `Ok ()` if every stage has started, otherwise the `Error` of the last one
that has not.

**Output to the errors.** In a session a `redirect` can have the kind `outputToErrors`, for `>&2`: the output goes to
where standard error goes at this point. It has no child, like `errorsToOutput`.

## Patterns

Every pattern is written as `(kind payload type @range children…)`. In the table, `t` stands for
`type @range`.

| Kind | Form before the children | Children, in order | Matches |
|---|---|---|---|
| `wildcard` | `(wildcard t` | none | anything |
| `bind` | `(bind n "name" t` | none | anything, and binds local `n` to it |
| `literal` | `(literal value t` | none | an equal value; `value` is an integer, a float, a string, `true`, `false` or `unit` |
| `tuple` | `(tuple t` | one for each element | a tuple |
| `list` | `(list t` | any number | a list of exactly that length |
| `cons` | `(cons t` | head, tail | a list that is not empty |
| `record` | `(record ("field"…) t` | one for each name | a record; listed fields only |
| `case` | `(case "Name" t` | one for each field of the case | that case, also `Some`, `None`, `Ok`, `Error` |
| `or` | `(or t` | two or more alternatives | any alternative |
| `as` | `(as n "name" t` | one | what the child matches, and binds local `n` to the whole value |

All alternatives of `or` bind the same locals. They are tried left to right, and the first that matches binds.
If the arm's guard then fails, the next arm is tried, not the next alternative. An arm has a pattern, an
optional guard and a body. Matches in a tree are always exhaustive.

## Marks

A mark stands on a place that needs a proof. It has a number unique in its file and one of these kinds.

| Kind | Stands on | The check fails if |
|---|---|---|
| `overflow` | `arith` `add`, `sub`, `mul`, `pow` on fixed-size integers; `div` on signed fixed-size integers; `negate` on fixed-size integers; calls of built-ins that declare it | the exact result does not fit the type |
| `divisionByZero` | `arith` `div` and `mod` on integers and `bigint`; calls of built-ins that declare it | the divisor is zero |
| `index` | `index` | the index is below 0 or not below the length |
| `narrowing` | `convert` to an integer type or `bigint` that cannot hold every value of the source type | the value does not fit; a float is checked after its fraction is dropped, and `nan` and infinities fail, which is the only way a conversion to `bigint` fails |
| `shiftAmount` | calls of built-ins that declare it, such as `shiftLeft` | the amount is below 0 or not below the type's width |
| `negativeExponent` | `arith` `pow` on integers and `bigint`; calls of built-ins that declare it | the exponent is negative |
| `notANumber` | `arith` on `f32` and `f64`, but for the forms below; calls of built-ins that declare it | the result is not a number |
| `unreachable` | `unreachable` | it is reached |
| `requires`, `ensures`, `invariant`, `assert`, `assume` | `unreachable` in the check of a clause, see below | it is reached, so the condition is false |

Integer `/` has the marks `divisionByZero` and, for signed types, `overflow`; `%` has only
`divisionByZero`. `convert` has a mark only if it narrows; converting to `f32` or `f64` never has one,
nor does converting an integer to `bigint`. Converting `f32` or `f64` to `bigint` has `narrowing`. A call of a built-in has the marks its catalogue entry declares. A node with two marks lists them in the order of the table.

**No float of a program is ever not-a-number.** Each operation that could make one has the mark `notANumber`, and what
comes from the host never is one. Infinity and -infinity are values. The mark is missing where a literal shows that the
result is a number, whatever the other operand is; a literal behind a `negate` counts, and each has to be finite:

| `arith` | No mark if |
|---|---|
| `add`, `sub` | an operand is a literal |
| `mul`, `div` | an operand is a literal other than 0 |
| `pow` | the exponent is a literal without a fraction |

`mod` always has it, and `negate` never. A literal is looked at with the value of its type, so one that `f32` rounds to 0
is 0.

Marks are numbered from 0 in the order of a depth-first walk that visits a node before its children. The
walk takes the functions in their order, then `main`.

Whether a mark is proven is not part of the tree. A separate table of proof results maps a mark to `open`,
`proven` or `keepCheck`; a mark not listed is `open`. Generated code checks every mark that is not
`proven`. `keepCheck` is a proof that rests on something unproven. A failed check names its file, mark and
location.

### Clauses

The check of a clause is `if condition then () else unreachable`, and the kind of the mark on the `unreachable` says
which clause it is. It is computed at these places:

- `requires`: in front of the body, behind the patterns that take the parameters apart.
- `ensures`: behind the body, whose value is bound to a local, and in front of each `exitWith` that leaves the
  function. So nothing in such a body is a tail call.
- `invariant`: in front of the condition of a `while`. In a `for` in front of the body, and a second time behind the
  loop, unless the condition names the element or a `break` leaves the loop.
- `assert` and `assume`: where they stand.

Whole numbers of different types in a condition are converted to `bigint`, and arithmetic on whole numbers is computed
as `bigint`. A condition is pure and ends. So generated code leaves out the condition too if the mark is proven.

A `requires` is a question about each use of the function, not about the place of its mark. In a module or session,
others can use the function, so there it is `keepCheck` at best.

### Unchecked clauses

Each function, and `main`, has a list `notChecked` of the kinds of clauses whose runtime checks are missing
from the tree: `where` anywhere, `requires` and `ensures` of a value without parameters, and all clauses of a local generic function that nothing uses. `uses` and `decreases` are not
listed: effects and measures that are not checked do not change what the code does. The text form also has the word
`decreases`, but the front end no longer writes it. The Isoline port refuses to compile
a function whose list is not empty, and refuses to compile the file if the list of `main` is not empty.

## Meaning

**Order.** Operands and arguments are evaluated left to right, the function before its arguments.
Elements and children are evaluated in the order listed, and records evaluate fields as written. `and`
and `or` stop early. `match` tries arms in order.

**Numbers.** Integer arithmetic without a failing mark is exact. `/` rounds toward zero; `%` takes the
sign of the left operand. Floating point follows IEEE 754. Converting a whole number to `f32` or `f64`
rounds; converting a float to an integer drops the fraction.

**Comparison.** `compare` on `str` goes by UTF-8 bytes. `lt`, `le`, `gt` and `ge` compare two `Size` by `bytes`,
two `TimeSpan` by `milliseconds` and two `DateTime` by `epoch`. `eq` and `ne` compare the contents of values, for
a record all its fields; two `DateTime` are equal exactly if their `epoch` is. `nan` equals nothing, also inside lists.

**Loops.** `forRange` includes both ends, never overflows and has no mark; step 0 gives no iterations. A
negative step counts down.

**Deferred evaluation.** A `lazy` body runs when the value is first forced, and only once. A `seq` body
runs as its elements are asked for.

A `lazy` body that needs its own value while it runs, for example through a `ref`, is a failed check of the running
program, with the message `a lazy value needs its own value`: cleanup runs, and `tryWith` does not catch it. It has no
mark, since the runtime notices it. If a body ends by a failure or Ctrl-C, the value stays unevaluated and may be forced
again.

**Building values.** Calls that build a list or string are never dropped, also when the result is unused. The one
exception: calls of `concat`, or of `append`, that are direct arguments of each other may be merged into one
step, without building the intermediate strings or lists, as long as the whole result is built. An
intermediate result bound by `let` is still built.

**Stopping.** A failed check ends the running script or prompt command, never the shell. `tryWith` cannot catch
it. Cleanup of `block` and `main` and the `finally` of `tryFinally` run after a failed check, after `exit` and
after Ctrl-C. They do not run when memory or stack runs out or the process is killed. Ctrl-C during cleanup prints
a warning, and the next one abandons cleanup. A script stopped by Ctrl-C ends with exit code 130. If nobody
reads its output any more, a script is stopped in the same way, but without a warning and with exit code 141. While a
`command` runs, Ctrl-C works as described under [Ctrl-C while a command runs](#ctrl-c-while-a-command-runs).

**Errors during cleanup.** An error during cleanup never replaces the failed check, `exit` or Ctrl-C that is
under way; it is printed. An `Error` returned by a closing function while nothing else is under way is printed
to standard error and the program goes on, the same as during an `exit`. After a failed check during cleanup,
the remaining cleanup still runs. If nothing was under way, that failed check becomes the reason the program
stops. If something was (a failed check, `exit` or Ctrl-C), it is printed and the first reason stays.

An `exit` during cleanup, while a failed check, `exit` or Ctrl-C is under way, is dropped without a message. An
`Error` that leaves `main` counts as under way too: an `exit` during its cleanup is dropped, the `Error` is printed
after the cleanup, and its exit code counts, so that a failure never looks like a success. A failed check or Ctrl-C
during that cleanup becomes the reason the program stops, and the `Error` is printed as well.

**Printing.**

| Value | Printed as |
|---|---|
| integer | decimal |
| float | see below; `nan`, `inf`, `-inf` |
| `bool` | `true`, `false` |
| `unit` | `()` |
| string | unquoted at the top, quoted and escaped inside other values |
| list | `[1; 2]` |
| tuple | `(1, 2)` |
| record, except the five below | `{ name = "a"; age = 1 }`, fields in declaration order; `{ }` for one without fields |
| union case, `option`, `result` | `Some 1`, `Circle 5.0`, `None`; several fields as `Rect (10, 20)`; no parentheses are added around a single field |
| function | `<function>` |
| `lazy` | `<lazy>`, without running it |
| `seq` | `<seq>`, without running it |
| `Size`, `TimeSpan`, `DateTime`, `FileMode`, `Markdown` of the module `builtin` | see below |
| opaque value | `<Name>`, the name of its type |
| `ref` | `ref ` followed by its content, printed as inside another value |

A float is printed with the fewest significant digits that read back equal, an `f32` as `f32`. Write the
value as d.ddd × 10^e. If -4 <= e < 16, it is printed in plain notation with at least one digit after the
point: `100.0`, `0.0001`. Otherwise it is printed as d.ddd without a trailing `.0`, then `e`, then the
exponent, with `-` if negative, no `+` and no leading zeros: `1e16`, `1.5e-7`. Zero is `0.0`, negative zero
`-0.0`.

`Size`, `TimeSpan`, `DateTime`, `FileMode` and `Markdown` print the same at the top and inside other values,
without quotes. None of them depends on the locale, the time zone or a setting.

- A `Size` of less than 1024 bytes, which includes every negative one, is the number of bytes and ` B`.
  Otherwise it is printed in the largest of `KB`, `MB`, `GB` and `TB` (powers of 1024) that it reaches, with
  one digit after the point, cut off and not rounded, and left out with the point if it is 0.
  Examples: `0 B`, `-2048 B`, `1 KB` (1075 bytes), `1.5 KB`, `1023.9 KB` (1048575 bytes), `2048 TB`.
- A `TimeSpan` of zero is `0ms`. Otherwise it is split into days, hours, minutes, seconds and milliseconds
  (`d`, `h`, `m`, `s`, `ms`), and the parts that are not 0 are written in this order, separated by one space.
  A negative one has one `-` in front of the whole. Examples: `1h 30m`, `1d 1h 1m 1s 1ms`, `-1m 30s`.
- A `DateTime` is printed as the time that its `epoch` stands for, in UTC, to the second, as
  `YYYY-MM-DD HH:MM:SS` with no zone marker. The calendar is the Gregorian one for all years. The year before 1
  is 0, and the one before that is -1. The year has at least four digits, with zeros in front if needed, and
  more if it is above 9999 or below -9999. If it is below 0, a `-` stands in front of the digits and does not
  count as one. The other parts always have two digits. Examples, by `epoch`:

  | `epoch` | Printed as |
  |---|---|
  | 0 | `1970-01-01 00:00:00` |
  | -1 | `1969-12-31 23:59:59` |
  | 1700000000 | `2023-11-14 22:13:20` |
  | 253402300800 | `10000-01-01 00:00:00` |
  | -62167219200 | `0000-01-01 00:00:00` |
  | -62167219201 | `-0001-12-31 23:59:59` |

- A `FileMode` is printed as the text that the built-in `formatMode` returns for it: nine characters for the
  lowest nine bits of `bits`, the highest of them first. They stand for read, write and execute of the owner,
  then of the group, then of others: `r`, `w` or `x` if the bit is 1, `-` if it is 0. All other bits are ignored.
  Examples: `rwxr-xr-x` (`bits` is 493), `rw-r--r--` (420), `---------` (0).
- A `Markdown` is printed as its `content`, unchanged: nothing is escaped, also inside other values.

A quoted string uses the escapes `\" \\ \n \t \r`, and `\u{…}` for other control characters, as in the
[text form](#text-form). A `ref` that is already being printed further out prints as `ref …`, so cycles end.

## Text form

The text form holds a whole tree. It can be written by hand and is validated when read.

```
(tree version "file name" kind ["name"]
  (types (id type)…)
  (uses entry…)
  type declarations…
  functions and values…
  (main (notChecked "kind"…) (cleanup (n target)…) statements…))
```

The version of this document is 4. It differs from version 3 only in what a session can contain. So a script or module
has version 3 as before, and a session has version 4 and always a name. A reader rejects everything else. `kind` is
`script`, `module` or `session`. A module has a name if the whole program knows it by another one than that of its file,
such as `"Tools.Text"`. `types`, `uses` and `main` are always written, also when empty, and so are the
`notChecked` and `cleanup` clauses of `main`. Everywhere else in a tree, a type is its id.

**Orders.** Three lists have one written order, whatever order the tree has them in:

- `captures`: ascending by the written number.
- `notChecked`: `requires ensures where decreases invariant assert assume`, each kind at most once.
- `uses`: modules, types, built-ins, imports, commands. Modules stand in the order of the `import` lines. Types,
  built-ins and imports are each sorted by module, then name, and commands by name, all compared by bytes.

A reader accepts the entries of `captures` and `notChecked`, and the entries within the types, built-ins,
imports and commands of `uses`, in any order. The modules keep the order they stand in. The groups of `uses` themselves must
stand in the order modules, types, built-ins, imports, commands, also when reading. No entry occurs twice, except
that a module can.

**Accepted text.** A reader takes at most 16 MiB of UTF-8 with at most 1,000 levels of nested parentheses.
Lines end with a line feed, or a carriage return and a line feed. A byte order mark is an error, and so is,
outside comments, a tab or a carriage return without a line feed. Comments must be valid UTF-8 too.

**Tokens** are `(`, `)`, words, numbers, strings and ranges, separated by spaces or line breaks. Strings use the
escapes `\n \t \r \" \\ \u{…}`; control characters are U+0000 to U+001F and U+007F to U+009F; `;` outside a
string starts a comment that runs to the end of the line. A range is `@line:column-line:column`. Lines and
columns start at 1, columns count Unicode characters, and the end column is one past the last character. A float
is written as it is printed.

**Layout**, so that a tree has one written form:

- The tree and each of its sections, type entries, `uses` entries, declarations, fields and cases of a
  declaration, expressions, patterns, `arm`, `guard`, `rec`, `set`, `input`, `program`, `builtinCommand`,
  `pattern` and `redirect` start a new line, indented two spaces more
  than the form they belong to.
- Everything else stays on the line of its form: payload, type, range, `tail`, clauses (also those
  of `main`), targets, and the fields of a union case.
- Closing parentheses follow the last token directly. Single spaces separate tokens. Lines end with a line
  feed, also the last one. No comments are written.
- In strings, only `"`, `\` and control characters are escaped, the latter as `\n`, `\t`, `\r` or
  `\u{…}` with lowercase hexadecimal digits and no leading zeros.

**Numbering.** The writer numbers types, locals, bindings and marks anew, each from 0:

- Types in the order in which functions, then `main`, first mention them, with parts before wholes, then
  those only mentioned in `uses`, in the sorted order of `uses`, then those only mentioned in type
  declarations. A value's declaration counts among the functions.
- Locals per top-level function, and in `main`, in the order of the places that bind them in the text.
- Bindings in the order of their declarations.
- Marks as described under [Marks](#marks).

The numbers of `tryWith` are kept as they are.

### Example

The file `inc.endo`:

<!-- endo-no-check -->
```endo
let inc x = x + 1
println (inc 41)
```

Its tree:

```
(tree 3 "inc.endo" script
  (types
    (0 i64)
    (1 (fun 0 0))
    (2 unit)
    (3 (var 0))
    (4 (fun 3 2)))
  (uses
    (builtin "println" (type 4) (arity 1) (generics ())))
  (function 0 "inc" (type 1) (arity 1) (generics) (params (0 "x" 0)) (captures) (notChecked)
    (arith add 0 @1:13-1:18 (marks (0 overflow))
      (local 0 0 @1:13-1:14)
      (int 1 0 @1:17-1:18)))
  (main (notChecked) (cleanup)
    (callDirect (builtin "println") 2 @2:1-2:17 (typeArgs 0)
      (callDirect (topLevel 0) 0 @2:10-2:16 (typeArgs)
        (int 41 0 @2:14-2:16)))))
```

## Changing this document

A change is a pull request of its own, agreed by both sessions (the one that builds the checker and the one
that builds the Isoline port), that raises the version number in the text form. Version 1 was agreed by both
sessions on 2026-12-22, versions 2 and 3 on 2026-12-23. Version 4 is a proposal of 2026-12-23.

A new kind of mark keeps the number, since a tree is only read by the endo that wrote it, and a reader rejects a kind
that it does not know. `notANumber` was added like that on 2026-12-25.
