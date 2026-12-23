# Tuples

Shows how to create tuples, destructure them via pattern matching, and define utility functions like `first`, `second`, and `swap`.

```endo
uses console

// Utility functions (user-defined via pattern matching)
let first t =
    match t with
    | (a, _) -> a

let second t =
    match t with
    | (_, b) -> b

let pair = (1, 2)

print "pair = ("
print (first pair)
print ", "
print (second pair)
println ")"

print "first (10, 20) = "
println (first (10, 20))
print "second (10, 20) = "
println (second (10, 20))

// Destructure with pattern matching
let sum_pair (t: (bigint, bigint)) =
    match t with
    | (a, b) -> a + b

print "(3 + 4) = "
println (sum_pair (3, 4))

// 3-element tuple: a type of its own, which first does not accept
let triple = (10, 20, 30)

print "triple.fst = "
println triple.fst

// Swap via pattern matching and reconstruction
let swap t =
    match t with
    | (a, b) -> (b, a)

let swapped = swap (1, 2)

print "swap (1, 2) = "
println swapped

// Pipeline through a function that uses first
let get_first t = first t

print "(5, 10) |> get_first = "
println ((5, 10) |> get_first)
```

## Key Techniques

- **Tuple creation** uses `(a, b)` syntax with comma-separated elements. Tuples can hold two or more elements of any type.
- **Tuple pattern matching** uses `| (a, b) -> body` to destructure a tuple into its components. The wildcard `_` can ignore elements you do not need.
- **Accessors** can be written with pattern matching, as `first` and `second` here. The library has `fst` and `snd` for pairs and `trd` for triples.
- **Tuple reconstruction** creates new tuples from destructured components, as shown in the `swap` function.
- Tuples work with **pipelines** just like any other value -- pass them through functions for transformation.
- **3-element tuples** (and larger) are supported. A function for pairs does not accept them; their parts are reached with `.fst`, `.snd` and `.trd`.

## See Also

- [Type System](../language/type-system.md)
- [Pattern Matching](../language/pattern-matching.md)
