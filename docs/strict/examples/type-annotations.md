# Type Annotations

Demonstrates Endo's optional type annotations on variable bindings, function parameters, return types, lambdas, and generic types like `option` and `result`.

```endo
uses console

// Annotated variable bindings
let x: i64 = 42

println x

let name: str = "Alice"

println name

let pi: f64 = 3.14159

println pi

let active: bool = true

println active

// Function with annotated parameters and return type
let add (x: bigint) (y: bigint): bigint = x + y

println (add 3 4)

// Mixed annotated and bare parameters
let scale (factor: bigint) n = factor * n

println (scale 3 7)

// Return type annotation
let square (x: i64): i64 = x * x

println (square 6)

// Annotated lambda expressions
let double = fun (x: bigint) -> x * 2

println (double 5)

let greet = fun (name: str) -> "Hello, " + name

println (greet "Bob")

// Multi-parameter annotated lambda
let mul = fun (x: bigint) (y: bigint) -> x * y

println (mul 4 5)

// Function type annotation on binding
let inc: bigint -> bigint = _ + 1

println (inc 9)

// Partial application preserves type annotations
let add10 = add 10

println (add10 20)

// Recursive function with annotations
let rec factorial (n: i64) (acc: bigint): bigint =
    match n with
    | 0 -> acc
    | _ -> factorial (n - 1) (acc * bigint n)

println (factorial 6 1)

// Annotated let-in expressions
let hundred = let a: i64 = 10 in a * a

println hundred

// Pipelines with annotated functions
let negate (x: bigint): bigint = 0 - x

println (5 |> double |> negate)

// Option and result type annotations
let maybe: option<i64> = Some 42

let m =
    match maybe with
    | Some v -> v
    | None -> 0

println m

let ok_val: result<i64, str> = Ok 100

let r =
    match ok_val with
    | Ok v -> v
    | Error _ -> 0

println r
```

## Key Techniques

- **Variable type annotations** use `let name: type = value` syntax. Base types include `i64`, `f64`, `str`, and `bool`; the number types are `i8` to `i64`, `u8` to `u64`, `f32`, `f64` and `bigint`.
- **Parameter annotations** wrap each parameter in parentheses: `(x: i64)`. Annotated and bare parameters can be mixed freely.
- **Return type annotations** appear after the parameter list: `let add (x: i64) (y: i64): i64 = ...`.
- **Lambda annotations** follow the same pattern: `fun (x: i64) -> body`.
- **Function type annotations** on bindings use arrow syntax: `let inc: bigint -> bigint = _ + 1`.
- **Generic type annotations** support parameterized types like `option<i64>` and `result<i64, str>`.
- **Type annotations are optional** -- Endo infers types automatically. An arithmetic operator whose operands stay open uses `i64`. Annotations serve as documentation and can catch type mismatches early.
- All annotated functions work seamlessly with **partial application** and **pipelines**, just like unannotated functions.

## See Also

- [Type System](../language/type-system.md)
- [Functions](../language/functions.md)
- [Variables & Bindings](../language/variables-and-bindings.md)
