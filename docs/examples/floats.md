# Floats

Working with floating-point numbers in Endo: arithmetic, conversions, comparisons, and interpolation.

```endo
uses console

let pi = 3.14

println pi

// Basic arithmetic
print "1.5 + 2.5 = "
println (1.5 + 2.5)
print "5.0 - 2.5 = "
println (5.0 - 2.5)
print "3.0 * 2.5 = "
println (3.0 * 2.5)
print "7.0 / 2.0 = "
println (7.0 / 2.0)
print "7.5 % 2.0 = "
println (7.5 % 2.0)

// Exponentiation
print "2.0 ** 3.0 = "
println (2.0 ** 3.0)

// Negation
print "-3.14 = "
println (-3.14)

// A whole number must be converted before it meets a float
let one = 1

print "f64 one + 2.5 = "
println (f64 one + 2.5)
print "2.5 + f64 one = "
println (2.5 + f64 one)

// Comparisons
let yesOrNo condition = if condition then "yes" else "no"

print "2.5 < 3.0 ? "
println (yesOrNo (2.5 < 3.0))
print "3.0 > 2.5 ? "
println (yesOrNo (3.0 > 2.5))
print "2.5 == 2.5 ? "
println (yesOrNo (2.5 == 2.5))

// Floats in an interpolated string
println $"pi={pi}"

// Functions with float arguments
let double x = x * 2.0

print "double 3.5 = "
println (double 3.5)

// Circle area
let radius = 5.0

let area = 3.14159 * radius * radius

print "area = "
println area
```

## Key Techniques

- **Float literals** use a decimal point (`3.14`, `2.0`). At least one digit must appear on each side of the decimal point.
- **All arithmetic operators** (`+`, `-`, `*`, `/`, `%`, `**`) work with floats, producing float results.
- **Integers and floats do not mix** by themselves. A whole number literal next to a float takes its type; a value of type `i64` is converted with `f64`.
- **Comparisons** (`<`, `>`, `==`, `!=`, `<=`, `>=`) work with float operands and return boolean values.
- **Text** with a float in it is made with an interpolated string: `$"pi={pi}"`.
- **Negation** works with float literals (`-3.14`) and float variables.
- Functions taking float arguments work identically to integer functions -- Endo's type inference handles the distinction transparently.

## See Also

- [Type System](../language/type-system.md)
- [Lexical Elements](../language/lexical-elements.md)
- [Operators & Pipelines](../language/operators-and-pipelines.md)
