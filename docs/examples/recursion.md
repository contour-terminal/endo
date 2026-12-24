# Recursion

Explores recursive functions in Endo, including tail-call optimized recursion, mutual recursion with `and`, and classic algorithms like factorial, Fibonacci, and GCD.

```endo
uses console

// Factorial with accumulator; None if the result does not fit
let rec factorial (n: i64) (acc: i64): option<i64> =
    match n with
    | 0 -> Some acc
    | _ -> factorial (n - 1) (checkedMul n acc)?

print "5! = "
println (factorial 5 1)
print "10! = "
println (factorial 10 1)
print "21! = "
println (factorial 21 1)

// Fibonacci with two accumulators that have no limits
let rec fib (n: i64) (a: bigint) (b: bigint): bigint =
    match n with
    | 0 -> a
    | _ -> fib (n - 1) b (a + b)

print "fib(10) = "
println (fib 10 0 1)
print "fib(20) = "
println (fib 20 0 1)

// Greatest common divisor (Euclidean algorithm)
let rec gcd (a: i64) (b: i64): i64
    decreases b
  =
    match b with
    | 0 -> a
    | _ -> gcd b (a % b)

print "gcd(48, 18) = "
println (gcd 48 18)
print "gcd(100, 75) = "
println (gcd 100 75)

// Sum 1..n
let rec sumTo (n: i64) (acc: bigint): bigint =
    match n with
    | 0 -> acc
    | _ -> sumTo (n - 1) (acc + bigint n)

print "sum(1..100) = "
println (sumTo 100 0)

// Countdown to zero (tests deep tail recursion)
let rec countdown (n: i64) =
    match n with
    | 0 -> 0
    | _ -> countdown (n - 1)

print "countdown(1000) = "
println (countdown 1000)

// Mutual recursion: `and` links two functions into a joint definition
let rec isEven (n: i64): bool =
    match n with
    | 0 -> true
    | _ -> isOdd (n - 1)
and isOdd (n: i64): bool =
    match n with
    | 0 -> false
    | _ -> isEven (n - 1)

print "isEven(4) = "
println (isEven 4)
print "isEven(7) = "
println (isEven 7)
print "isOdd(5) = "
println (isOdd 5)
print "isOdd(8) = "
println (isOdd 8)

// Recursion with if-then-else instead of match
let rec fact (n: i64) (acc: i64): option<i64> =
    if n <= 1 then Some acc
    else fact (n - 1) (checkedMul acc n)?

print "fact(6) = "
println (fact 6 1)

// Pipeline into a recursive function
print "countdown via pipe = "
println (10 |> countdown)
```

## Key Techniques

- **`let rec`** declares a recursive function. Without `rec`, the function name is not in scope within its own body.
- **Accumulator pattern** transforms naive recursion into tail recursion. Instead of building up a chain of deferred operations, results are accumulated in an extra parameter (e.g., `factorial n acc` instead of `n * factorial (n-1)`).
- **Tail-call optimization** -- when the recursive call is in tail position (the very last operation), Endo optimizes it into a loop, preventing stack overflow even for deep recursion (demonstrated by `countdown 1000`).
- **Ending** has to be visible to the checker, or the function declares `uses diverge`. A parameter that counts down is enough.
- **Mutual recursion** uses `and` to link two or more functions that call each other. Both `isEven` and `isOdd` are defined together and can reference each other freely.
- **Pattern matching in recursion** is the idiomatic way to define base cases (`| 0 -> acc`) and recursive cases (`| _ -> recurse ...`).
- **`if-then-else`** can be used instead of match for simple two-branch recursion, as shown in the `fact` function.
- Recursive functions are first-class values and work with **pipelines** just like any other function.

## See Also

- [Functions](../language/functions.md)
- [Pattern Matching](../language/pattern-matching.md)
- [Control Flow](../language/control-flow.md)
