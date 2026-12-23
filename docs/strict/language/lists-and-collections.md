---
title: Lists and Collections
description: Lists, ranges, comprehensions, the functions for lists, and tuples.
---

# Lists and Collections

The one type for several values is `list<'a>`. All its elements have the same type, and a list never changes;
functions give new lists. There are no arrays, maps or sets.

## Lists

<!-- tests-strict/docs/lists.endo -->
<!-- endo-no-check -->
```endo
uses console

let xs = [10; 20; 30]

println (0 :: xs, xs @ [40; 50])
# => ([0; 10; 20; 30], [10; 20; 30; 40; 50])

println (xs[1], length xs, isEmpty xs)
# => (20, 3, false)

println (head xs, last xs, nth 7 xs)
# => (Some 10, Some 30, None)

println (tail xs, take 2 xs, drop 2 xs)
# => ([20; 30], [10; 20], [30])
```

- Elements are separated by `;`, also at the end of a line. Commas work too, so `[1, 2]` is the list `[1; 2]`; a
  list with one pair is `[(1, 2)]`. Both signs in one list, as in `[1, 2; 3]`, are an error, since `[1; 2; 3]` or
  `[(1, 2); 3]` can be meant.
- `x :: xs` puts one element in front and `xs @ ys` joins two lists. `+` does not work on lists.
- `xs[i]` counts from 0. An index outside of the list stops the program. `nth i xs` gives an `option` instead.
- `head`, `last` and `nth` give an `option`. `tail` of an empty list is empty.
- Lists are chains: the first element is reached at once, but `xs[i]`, `length` and `last` take time in proportion
  to their way through the list.
- `length xs` can also be written `xs.length`, and so on for `head`, `tail`, `last` and `isEmpty`.
- An empty list whose type nothing tells needs an annotation: `let none: list<str> = []`.

Lists are taken apart with [patterns](pattern-matching.md#patterns) such as `[]` and `first :: rest`.

## Ranges

<!-- tests-strict/docs/ranges.endo -->
<!-- endo-no-check -->
```endo
uses console

println ([1..5], [5..1])
# => ([1; 2; 3; 4; 5], [])

println ([1..2..6], [10..-5..0])
# => ([1; 3; 5], [10; 5; 0])

println ['a'..'d']
# => ["a"; "b"; "c"; "d"]
```

- Both ends are included. The number in the middle is the distance.
- A range whose end cannot be reached is empty.
- Ranges exist for whole numbers and for single characters, not for floating point numbers.

## Comprehensions

<!-- tests-strict/docs/comprehensions.endo -->
<!-- endo-no-check -->
```endo
uses console

println [for x in [1..5] -> x * x]
# => [1; 4; 9; 16; 25]

println [for x in [1..10] when x % 3 == 0 -> x]
# => [3; 6; 9]

println [for x in [1; 2] -> for y in ["a"; "b"] -> $"{x}{y}"]
# => ["1a"; "1b"; "2a"; "2b"]

let numbers (texts: list<str>): result<list<i64>, str> =
    Ok [for text in texts -> (parseI64 text)?]

println (numbers ["1"; "2"], numbers ["1"; "x"])
# => (Ok [1; 2], Error "not a whole number")
```

- `[for x in xs -> value]` computes a value for each element. `when` takes only some of them.
- With two `for`, the second one runs completely for each element of the first.
- The name can be a pattern that always fits: `[for (a, b) in pairs -> a * b]`.
- `?` works in it as in any other expression, and ends the function around the list.

## Functions

<!-- tests-strict/docs/list_functions.endo -->
<!-- endo-no-check -->
```endo
uses console

let xs = [3; 1; 2; 3]

println (xs |> filter (_ > 1) |> map (fun x -> x * 10))
# => [30; 20; 30]

println (sum xs, xs |> fold "" (fun text x -> text + toText x))
# => (9, "3123")

println (sort xs, sortBy (fun x -> -x) xs, reverse xs, distinct xs)
# => ([1; 2; 3; 3], [3; 3; 2; 1], [3; 2; 1; 3], [3; 1; 2])

println (exists (_ == 2) xs, forall (_ == 2) xs, find (_ < 3) xs)
# => (true, false, Some 1)

println (zip ["a"; "b"] [1; 2], flatten [[1]; [2; 3]])
# => ([("a", 1); ("b", 2)], [1; 2; 3])

println (["pear"; "fig"; "plum"] |> groupBy byte_length)
# => [(4, ["pear"; "plum"]); (3, ["fig"])]
```

| Function | Result |
|---|---|
| `map f xs`, `filter p xs` | each element changed by `f`; only those for which `p` is true |
| `each f xs` | nothing; calls `f` for each element |
| `fold start f xs` | `f (f start a) b` and so on: one value from all elements |
| `reduce f xs` | like `fold`, starting with the first element; an `option` |
| `sum xs`, `checkedSum xs` | the sum; as an `option`, `None` if it does not fit |
| `find p xs`, `exists p xs`, `forall p xs` | the first match as an `option`; whether there is one; whether all match |
| `sort xs`, `sortBy key xs` | from small to large, by the element or by what `key` gives for it |
| `groupBy key xs` | pairs of a key and all elements with it, keys in the order in which they first appear |
| `distinct xs` | each value once, the first one stays |
| `reverse`, `take n`, `drop n` | the other way round; the first `n`; all but the first `n` |
| `zip xs ys`, `flatten lists` | pairs, as long as the shorter list; one list from several |
| `join separator texts` | one text |
| `range a b`, `rangeStep a step b`, `replicate n x` | the same as `[a..b]` and `[a..step..b]`; `n` times `x` |

- The list is always the last argument, so that these functions work behind [`|>`](operators-and-pipelines.md).
- They have no module in front: it is `map`, not `List.map`.
- Functions that build a new list, such as `map`, `filter`, `sort` and `take`, need space on the stack for each
  element, and so does a comprehension. In a trial they worked for 5,000 elements; with 20,000, the program stopped
  with [`out of stack`](error-handling.md#when-a-program-stops). `for`, `each`, `fold` and `sum` have no such limit.
- `sort` needs elements that have an order, see [Comparison](type-system.md#comparison). Tuples have none; use
  `sortBy`.
- `length` counts elements. For texts, there are `byte_length`, `codepoint_length` and `grapheme_length`.

## Tuples

<!-- tests-strict/docs/tuples.endo -->
<!-- endo-no-check -->
```endo
uses console

let pair = ("Ann", 30)
let (name, age) = pair

println (name, age, pair.fst, snd pair)
# => ("Ann", 30, "Ann", 30)
```

A tuple has a fixed number of parts, which can have different types. `.fst`, `.snd` and `.trd` read the first three
parts; the functions `fst` and `snd` take pairs only, and `trd` takes a tuple of three. Others are read with a
pattern: `let (_, _, _, d) = q`.

If the parts need names, use a [record](type-system.md#records).
