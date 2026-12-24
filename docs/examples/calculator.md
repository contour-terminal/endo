# Calculator

A simple calculator that combines functions, pattern matching, partial application, pipelines, and tail recursion into a cohesive example.

```endo
uses console

// The checked operations return None if the result does not fit, or if the divisor is zero.

// Dispatch operations by code using match
let apply (op: i64) (x: i64) (y: i64): option<i64> =
    match op with
    | 1 -> checkedAdd x y
    | 2 -> checkedSub x y
    | 3 -> checkedMul x y
    | 4 -> checkedDiv x y
    | _ -> None

let show (value: option<i64>): str =
    match value with
    | Some n -> toText n
    | None -> "no result"

print "10 + 5 = "
println (show (apply 1 10 5))
print "10 - 5 = "
println (show (apply 2 10 5))
print "10 * 5 = "
println (show (apply 3 10 5))
print "10 / 5 = "
println (show (apply 4 10 5))
print "10 / 0 = "
println (show (apply 4 10 0))

// Partial application
let add10 = apply 1 10

let double = apply 3 2

let square (x: i64) = checkedMul x x

print "add10 5 = "
println (show (add10 5))
print "double 7 = "
println (show (double 7))
print "square 9 = "
println (show (square 9))

// Pipelines
print "5 |> double |> add10 = "
println (5 |> double |> Option.bind add10 |> show)
print "3 |> square |> double = "
println (3 |> square |> Option.bind double |> show)

// Tail-recursive accumulator for summing 1..n
let rec accumulate (n: i64) (acc: i64): option<i64> =
    match n with
    | 0 -> Some acc
    | _ -> accumulate (n - 1) (checkedAdd acc n)?

print "sum 1..10 = "
println (show (accumulate 10 0))
```

## Key Techniques

- **Operation dispatch** uses pattern matching on an integer code to select which function to call, demonstrating a common dispatch-table pattern.
- **Arithmetic on `i64`** has to stay in range. The checked operations (`checkedAdd`, `checkedDiv`, …) return `None` if the result does not fit or the divisor is zero.
- **Partial application** creates specialized functions from general ones: `apply 1 10` becomes `add10`, `apply 3 2` becomes `double`.
- **Pipeline composition** chains transformations left to right: `5 |> double |> Option.bind add10` reads as "take 5, double it, then add 10, unless there is no result."
- **Tail-recursive accumulation** sums a range without stack overflow by passing the running total as an accumulator parameter.
- This example illustrates how Endo's features compose naturally -- functions, pattern matching, partial application, and pipelines work together seamlessly.

## See Also

- [Functions](../language/functions.md)
- [Pattern Matching](../language/pattern-matching.md)
- [Operators & Pipelines](../language/operators-and-pipelines.md)
