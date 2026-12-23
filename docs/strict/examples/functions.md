# Functions

A tour of Endo's function features: named functions, lambdas, closures, partial application, pipelines, and let-in expressions.

```endo
uses console

// bigint has no limits, so these functions work for every argument. Arithmetic on i64 has to stay in
// range; checkedAdd and its relatives say when it does not.

// Named functions
let double (x: bigint) = x * 2

println (double 5)

let add (x: bigint) (y: bigint) = x + y

println (add 3 4)

let compute (x: bigint) (y: bigint) = (x + y) * 2

println (compute 3 4)

// Lambda expressions (anonymous functions)
let triple: bigint -> bigint = _ * 3

println (triple 5)

let seven = (fun (x: bigint) (y: bigint) -> x + y) 3 4

println seven

// Closures capture variables from enclosing scope
let multiplier: bigint = 10

let scale: bigint -> bigint = _ * multiplier

println (scale 7)

let offset: bigint = 100

let addOffset (x: bigint) = x + offset

println (addOffset 5)

// Partial application (currying)
let add5 = add 5

println (add5 10)

let mul (x: bigint) (y: bigint) (z: bigint) = x * y * z

let mul2 = mul 2

let mul2x3 = mul2 3

println (mul2x3 4)

// Pipelines: value |> function
println (5 |> double)

let inc (x: bigint) = x + 1

println (5 |> double |> inc)

println (10 |> add 5)

// Pipelines with inline lambdas
println (bigint 5 |> (_ * 2) |> (_ + 1))

// Let-in expressions (scoped bindings)
println (let x = 7 in x * 3)

let r =
    let a = 1 in
        let b = 2 in a + b

println r

// Functions as values
let f = add

println (f 3 4)
```

## Key Techniques

- **Named functions** are defined with `let name params = body`. Multi-parameter functions are curried automatically.
- **Lambda expressions** use `fun params -> body` syntax, creating anonymous functions that can be assigned to variables or passed inline.
- **Closures** capture variables from their enclosing scope. Both lambdas and named functions can close over outer bindings.
- **Partial application** applies fewer arguments than a function expects, returning a new function that takes the remaining arguments. This is a natural consequence of currying.
- **Pipelines** (`|>`) pass the left-hand value as the last argument to the right-hand function, enabling a left-to-right data flow style. Pipelines chain naturally: `5 |> double |> inc`.
- **Let-in expressions** create scoped bindings that are only visible within the `in` body. They can be nested for multi-step computations.
- **Functions as values** -- functions are first-class citizens and can be assigned to variables, passed as arguments, and returned from other functions.

## See Also

- [Functions](../language/functions.md)
- [Operators & Pipelines](../language/operators-and-pipelines.md)
- [Variables & Bindings](../language/variables-and-bindings.md)
