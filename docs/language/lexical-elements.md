---
title: Lexical Elements
description: Lines and indentation, comments, names, reserved words, numbers and texts.
---

# Lexical Elements

A file is text in UTF-8.

## Lines and Indentation

- A statement ends at the end of its line. It goes on in the next line if that one is indented more, or if a
  parenthesis, bracket or brace is still open.
- What belongs to a function, branch, arm or loop is indented, and all its statements start in the same column.
- Several statements on one line are separated by `;`.
- Indentation uses spaces. A tab is an error.
- `{ …; … }` is a block on one line: `{ let q = 3; q + 1 }`.

## Comments

| Form | Reaches |
|---|---|
| `# text`, `// text` | to the end of the line |
| `(* text *)` | to its end, also over several lines, and with others inside |

A first line such as `#!/usr/bin/env endo` is a comment as well. On the line of a command, `//` needs a space behind
it, see [Comments](command-execution.md#comments).

## Literals

<!-- tests/docs/literals.endo -->
<!-- endo-no-check -->
```endo
uses console

println (42, 0xff, 0b101, 0o17)
# => (42, 255, 5, 15)

println (2.0, 1.5e-3, 1e3)
# => (2.0, 0.0015, 1000.0)

println (10MB, 90s, 1.5h)
# => (10 MB, 1m 30s, 1h 30m)

println "a \"quoted\" word, \u{e9} and \$5"
# => a "quoted" word, é and $5

println 'as written: \n $x {y}'
# => as written: \n $x {y}

println $"{1 + 2} and {{braces}}"
# => 3 and {braces}

(* a comment (* inside of another *) goes on *) println "code" // the rest of the line is a comment
# => code
```

### Numbers

- `42`, hexadecimal `0xff`, octal `0o17`, binary `0b101`.
- `2.0` and `1.5e-3` are floating point numbers. There is a digit on both sides of the point; `5.` and `.5` are
  errors.
- There is no separator between digits, and no letter that gives the type, such as `5u8`. Write `u8 5`, or
  `let x: u8 = 5`.
- Which type a number gets is described under [Numbers](type-system.md#numbers).

### Sizes and Times

A number with one of the units `B`, `KB`, `MB`, `GB`, `TB`, `ms`, `s`, `min` and `h` directly behind it is a [size
or a time](type-system.md#sizes-and-times).

### Texts

| Form | Meaning |
|---|---|
| `"…"` | with escapes |
| `'…'` | exactly as written, also a `\` |
| `$"…"` | with escapes, and with values in `{…}`. `{{` and `}}` are braces |

The escapes are `\"`, `\\`, `\n`, `\t`, `\r`, `\$`, and `\u{…}` with the hexadecimal number of a character. Any
other `\` is an error. A text can go over several lines, and then has the line breaks in it.

A `$` in front of a letter from A to Z, `_`, a digit or one of `{ ( * @ # $ ? !` is an error in `"…"`, because no
value is put in: see [Texts](type-system.md#texts).

## Names

- A name starts with a letter or `_`, and goes on with letters, digits and `_`. Letters of all languages count. A
  `-` belongs to the name if a letter from A to Z, large or small, follows.
- So `a-b` is one name, while `n-1` is `n - 1`. Write `a - b` for the difference of two names; the error proposes
  that.
- Types, cases of unions and modules start with a capital letter, other names usually with a small one. In a
  pattern, a word with a capital letter is always a case.
- `_` alone is a [placeholder](functions.md#placeholders), or a part of a pattern that is not needed.

### Reserved Words

`and`, `as`, `break`, `continue`, `do`, `elif`, `else`, `export`, `false`, `finally`, `for`, `fun`, `if`, `in`,
`lazy`, `let`, `manual`, `match`, `mut`, `of`, `private`, `rec`, `ref`, `return`, `seq`, `then`, `true`, `try`,
`type`, `unreachable`, `use`, `when`, `while`, `with`, `yield`

None of them can be the name of something. These have a meaning only in certain places, and can be names elsewhere:
`assert`, `assume`, `because`, `decreases`, `ensures`, `gc`, `invariant`, `requires`, `result`, `self`, `uses`, `where`.
To avoid confusion, choose other names.

Some names are kept free for a later version of the language, so that no program breaks when it comes. A type cannot
be called `crosses`, `ieee32`, `ieee64`, `lent` or `own`. A value, function, parameter or property cannot be called
`extern`, `ieee32`, `ieee64`, `tryF32`, `tryF64`, `tryIeee32`, `tryIeee64` or `unsafe`. Fields of records can have any
of these names.

## Operators

See [Operators and pipelines](operators-and-pipelines.md).
