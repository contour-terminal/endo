---
title: Control Flow
description: if, for, while, break and continue in files.
---

# Control Flow

## `if`

<!-- tests/docs/branches.endo -->
<!-- endo-no-check -->
```endo
uses console

let describe (temperature: f64): str =
    if temperature < 0.0 then "freezing"
    elif temperature < 25.0 then "mild"
    else
        let above = temperature - 25.0
        $"{above} degrees too warm"

println (describe 10.0)
# => mild

println (describe 27.5)
# => 2.5 degrees too warm

if describe 10.0 == "mild" then
    println "no coat"
    println "no hat"
# => no coat
# => no hat
```

- The condition is a `bool`. A number or a text is an error there.
- `if` is an expression: it gives the value of the branch that is taken. All branches have the same type.
- Without `else`, the branch must be something that gives no value, such as `println`. `let x = if c then 1` is an
  error.
- A branch can be on the same line, or be a block of its own in the next lines, indented. There is no `end`.
- `else if` can be written `elif`.
- On one line, an `if` inside of a larger expression goes into parentheses: `(if n > 0 then 5 else 6) + 1`.

For a choice between several forms of a value, use [`match`](pattern-matching.md).

## `for`

<!-- tests/docs/loops.endo -->
<!-- endo-no-check -->
```endo
uses console

for name in ["Ann"; "Bob"] do
    println name
# => Ann
# => Bob

for i in 1..10 do
    if i == 2 then continue
    if i == 4 then break
    println i
# => 1
# => 3

for (name, age) in [("Ann", 30); ("Bob", 12)] do println $"{name} is {age}"
# => Ann is 30
# => Bob is 12
```

- `for` runs over a list, a range or a [sequence](lazy-evaluation.md#sequences). Texts, options and other values
  cannot be used directly; `graphemes text` gives the characters of a text as a list.
- `1..10` includes both ends. `10..-1..1` counts down, `1..2..9` takes every second number.
- The name can be a pattern that always fits, such as `(name, age)`.
- The body gives no value. A value in it that is not used is an error.
- `for x in xs when …` exists only in a [comprehension](lists-and-collections.md#comprehensions). In a loop, use
  `if` in the body.
- There is no `for i = 1 to 10`, and no `done`.

`xs |> each f` calls `f` for each element, without a loop. A new list from an old one is shorter with [`map`,
`filter`](lists-and-collections.md#functions) or a comprehension than with a loop.

## `while`

<!-- tests/docs/while_loop.endo -->
<!-- endo-no-check -->
```endo
uses console

let steps (start: bigint): bigint =
    let mut n = start
    let mut count: bigint = 0
    while n != 1 do
        n <- if n % 2 == 0 then n / 2 else 3 * n + 1
        count <- count + 1
    count

println (steps 6)
# => 8
```

A `while` loop goes on as long as its condition is true. What changes from one round to the next is a `let mut` or a
`ref`.

A loop has to [end](effects.md#what-ends): something that its condition looks at grows or shrinks by a fixed amount in each
round, or a `decreases` at the start of its body names what gets smaller. Otherwise the function or script says
`uses diverge`. An [`invariant`](contracts.md) there says what holds in front of each round.

## Leaving a Loop

- `break` ends the innermost loop, `continue` goes on with its next round.
- Both stand only inside of a loop. A function that is defined in the loop, also `fun x -> …`, does not count as
  inside.
- Neither can leave a `finally`.
- To leave a function early, there is only [`?`](error-handling.md#passing-an-error-on). There is no `return`. If a
  loop looks for something, a recursive function or `find` is often clearer.

## Commands

A command on a line of its own that fails ends the script or function. Its exit code is no condition:
`if & cmd then` is an error. Use `match` on the result; see [Failure](command-execution.md#failure).
