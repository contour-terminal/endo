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
- It contains no contracts, conditions, value parameters on types or commands. They come in later versions. Each function says
  which clauses are [left out](#unchecked-clauses), and `main` does the same.

Words used below: a *function* is a top-level function or a lambda. `main` is the list of the file's
top-level statements. A tree has the kind `script`, `module` or `session`.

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
`builtin`. A type declared by a module has as its module the file name without directories and
`.endo`. The name of a module begins with an upper-case letter, because only such files can be imported. So no
module is called `builtin`. A type declared by a script or session file has the module `""`.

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
`outlivesCommand`, which is false in every file and used by the prompt later. A binding of an inline module is a
top-level binding named `Module.name`.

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

The tree lists under `uses` every imported or built-in function and type it uses, so that it needs no
other file.

| Entry | Text form |
|---|---|
| imported module | `(module "name")` |
| type | a type declaration as above, with module, name, fields, cases and closing function |
| built-in function or value | `(builtin "name" (type t) (arity a) (generics …) [(marks kind…)])` |
| imported function or value | `(import "module" "name" (type t) (arity a) (generics …))` |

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
got its value is not closed. Modules have none.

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
| `assign` | `(assign target t` | the new value | | `unit`; `target` is `(local n)` or `(topLevel n)` of a mutable one |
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
program prints an `Error`'s content to standard error and ends with exit code 1, after cleanup; on `None` it prints
nothing and also ends with exit code 1. With `(try n)`,
the value has exactly the type in the `catches` clause of that `tryWith`, and the arms' patterns match that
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
| `let export X = e` | a binding followed by a call of `Env.set` |
| a property | one or two functions |
| a binding in an inline module | a top-level binding named `Module.name` |
| `force` | a call of the built-in `force` |
| `args` | the built-in value `args`, of type `list<str>` |

`$"…"` becomes nested calls of `concat`, which takes two arguments, nested to the left over its text parts
and `toText` of each hole. A hole of type `str` is used directly, empty text parts are left out, and a single
part stands alone; with no part at all it is the empty string. With `n: i64` and `s: str`, `$"{n} {s}"` is
`concat (concat (toText n) " ") s`.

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
| `unreachable` | `unreachable` | it is reached |

Integer `/` has the marks `divisionByZero` and, for signed types, `overflow`; `%` has only
`divisionByZero`. `convert` has a mark only if it narrows; converting to `f32` or `f64` never has one,
nor does converting an integer to `bigint`. Converting `f32` or `f64` to `bigint` has `narrowing`. A call of a built-in has the marks its catalogue entry declares. Floating point arithmetic has no
marks. A node with two marks lists them in the order of the table.

Marks are numbered from 0 in the order of a depth-first walk that visits a node before its children. The
walk takes the functions in their order, then `main`.

Whether a mark is proven is not part of the tree. A separate table of proof results maps a mark to `open`,
`proven` or `keepCheck`; a mark not listed is `open`. Generated code checks every mark that is not
`proven`. `keepCheck` is a proof that rests on something unproven. A failed check names its file, mark and
location.

### Unchecked clauses

Each function, and `main`, has a list `notChecked` of the kinds of clauses whose runtime checks are missing
from the tree: `requires`, `ensures`, `where`, `decreases`, `invariant`, `assert`, `assume`. `uses` is not
listed: effects that are not checked do not change what the code does. The Isoline port refuses to compile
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

**Building values.** Calls that build a list or string are never dropped, also when the result is unused. The one
exception: calls of `concat`, or of `append`, that are direct arguments of each other may be merged into one
step, without building the intermediate strings or lists, as long as the whole result is built. An
intermediate result bound by `let` is still built.

**Stopping.** A failed check ends the running script or prompt command, never the shell. `tryWith` cannot catch
it. Cleanup of `block` and `main` and the `finally` of `tryFinally` run after a failed check, after `exit` and
after Ctrl-C. They do not run when memory or stack runs out or the process is killed. Ctrl-C during cleanup prints
a warning, and the next one abandons cleanup.

**Errors during cleanup.** An error during cleanup never replaces the failed check, `exit` or Ctrl-C that is
under way; it is printed. An `Error` returned by a closing function while nothing else is under way is printed
to standard error and the program goes on, the same as during an `exit`. After a failed check during cleanup,
the remaining cleanup still runs. If nothing was under way, that failed check becomes the reason the program
stops. If something was (a failed check, `exit` or Ctrl-C), it is printed and the first reason stays.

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
| record, except the five below | `{ name = "a"; age = 1 }`, fields in declaration order |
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
(tree version "file name" kind
  (types (id type)…)
  (uses entry…)
  type declarations…
  functions and values…
  (main (notChecked "kind"…) (cleanup (n target)…) statements…))
```

The version of this document is 2. A reader rejects a tree with any other version. `kind` is `script`,
`module` or `session`. `types`, `uses` and `main` are always written, also when empty, and so are the
`notChecked` and `cleanup` clauses of `main`. Everywhere else in a tree, a type is its id.

**Orders.** Three lists have one written order, whatever order the tree has them in:

- `captures`: ascending by the written number.
- `notChecked`: `requires ensures where decreases invariant assert assume`, each kind at most once.
- `uses`: modules, types, built-ins, imports. Modules stand in the order of the `import` lines. Types, built-ins
  and imports are each sorted by module, then name, compared by bytes.

A reader accepts the entries of `captures` and `notChecked`, and the entries within the types, built-ins and
imports of `uses`, in any order. The modules keep the order they stand in. The groups of `uses` themselves must
stand in the order modules, types, built-ins, imports, also when reading.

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
  declaration, expressions, patterns, `arm`, `guard` and `rec` start a new line, indented two spaces more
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
(tree 2 "inc.endo" script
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
sessions on 2026-12-22, version 2 on 2026-12-23.
