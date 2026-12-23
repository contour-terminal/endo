# Union Fields

Demonstrates Endo's named union fields: defining variants with `of name: type` syntax, constructing values, dot-notation field access, and printing.

```endo
uses console

// --- Named fields ---
// Dot-access works for a field that every case has. For others, use match.

type Shape =
    | Circle of radius: i64
    | Ring of radius: i64 * width: i64

let c = Circle 42

print "c = "
println c
print "c.radius = "
println c.radius

let ring = Ring (10, 2)

print "ring = "
println ring
print "ring.radius = "
println ring.radius

// --- Multi-field variant ---

type Rect =
    | Rect of w: i64 * h: i64

let r = Rect (10, 20)

print "r = "
println r
print "r.w = "
println r.w
print "r.h = "
println r.h

// --- Mixed variants (named, unnamed, and unit) ---

type Foo =
    | A of x: i64
    | B of i64
    | C

let a = A 10

let b = B 99

let fc = C

print "a = "
println a
print "b = "
println b
print "fc = "
println fc

// --- Dot-access in expressions ---

let area = r.w * r.h

print "area = "
println area

let doubled = Circle (c.radius * 2)

print "doubled.radius = "
println doubled.radius

// --- Pattern matching ---

let describe_shape s =
    match s with
    | Circle radius -> $"circle with radius {radius}"
    | Ring (radius, width) -> $"ring with radius {radius} and width {width}"

println (describe_shape c)
println (describe_shape ring)

// --- Practical example: area computation ---

type Figure =
    | Sq of side: i64
    | Tri of base: i64 * height: i64

let fig_area f =
    match f with
    | Sq s -> s * s
    | Tri (b, h) -> b * h / 2

let sq = Sq 5

let tri = Tri (6, 4)

print "sq area = "
println (fig_area sq)
print "tri area = "
println (fig_area tri)
```

## Key Techniques

- **Named field syntax** uses `| Constructor of name: type` to give fields descriptive names within union variants.
- **Multi-field variants** combine named fields with tuple syntax: `| Rect of w: int * h: int`.
- **Dot-notation access** (`value.field`) reads a field without pattern matching, if every case of the union has that field. Otherwise use `match`.
- **Printing** shows the case and its values, such as `Circle 42` and `Rect (10, 20)`.
- **Mixed variants** allow named, unnamed, and unit variants in the same union type.
- **Pattern matching** takes the values of a case apart, whether its fields have names or not.

## See Also

- [Type System](../language/type-system.md)
- [Pattern Matching](../language/pattern-matching.md)
- [Records](records.md)
