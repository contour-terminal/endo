---
title: Formatting
description: What `endo format` does with files of the strict language.
---

# Formatting

`endo format` rewrites `.endo` files in one style. Until the move to the strict language, the
formatter of that language is asked for by name, in builds that have it:

```bash
endo format --engine=isoline script.endo            # rewrite the file
endo format --engine=isoline --check script.endo    # exit 1 if it would change
endo format --engine=isoline --stdout script.endo   # print the result
endo format --engine=isoline --recursive src        # every .endo file below a folder; links out of it are named, not followed
```

## What it keeps

The formatter reads its own result again. It has to give the same program and the same comments, each
between the same words.

- A file with a mistake is left as it is, and the mistake is shown.
- A statement that the formatter would change stays as written. It is named on standard error. This is
  a mistake of `endo format`; please report it.
- A statement with a `(* … *)` between two words of its code, or a comment behind a `|>`, `&&` or `||` that
  ends a line, can stay as written too. That is not a mistake, so nothing is said.
- A file is written beside itself and then put in its place. If anything fails, the old file stays, a
  message says why, and the exit code is 1.

## Switching it off

Between `# endo format off` and `# endo format on`, lines stay as written. They move as a whole if the
block they are in is indented differently. Without `# endo format on`, this goes to the end of the block,
or of the file at the top level.

```endo
uses console

# endo format off
let table = [
    1;  0;
    0;  1
]
# endo format on

println table
```

The two comments work between statements, not inside a list or another expression.

## Line ends and the byte order mark

The result has LF line ends and no byte order mark. CR LF becomes LF, except inside strings. On
Windows, `endo format` reads and writes files with CR LF line ends, as other programs there do.

## Style

| Where | Choice |
|-------|--------|
| Indentation and line width | 4 spaces, 100 columns; see [Settings](#settings) |
| Blank lines | yours stay, one at most; a top-level definition of several lines stands apart |
| `if` with `else` | `if c then a` and `else b` on two lines if short, else the bodies are indented |
| `match`, `try` | each arm on its own line, in the column of the keyword's line; a short body behind `->` |
| `\|>`, `>>`, `<<`, `&&`, `\|\|` | one line if it fits, else one operator per line, indented |
| Behind an `if` or `match` | such an operator stays in their column, so that it applies to all of it |
| Lists, records, tuples | one line if it fits, else one element per line |
| Braces `{ … }` of a block | one line only if written so and it fits |
| `uses`, `requires`, `ensures`, `decreases` | each on its own line, indented; `=` alone on the next |
| `invariant`, `decreases` of a loop | first lines of the loop body |
| Cases of a union | one per line |
| `;` between statements | each statement on its own line |
| Words of commands, strings, numbers, redirects, patterns | as written |
| A long command | broken before `\|` only |
| A long call | broken inside brackets and `fun` arguments only |
| Comments | as written; one behind code stays behind its line |

Some lines can stay longer than the limit: patterns, types, the arguments of a command and operators
other than those above are not broken.

## Settings

The file `.endo-format` in the folder of the first file given, or above it, sets the style.
`--config FILE` names another one.

```yaml
# .endo-format
indentWidth: 4                # spaces for each level
useSpaces: true               # false: one tab for each level
maxLineWidth: 100             # the width to stay within
trailingNewline: true         # end the file with a line break
blankLinesBetweenTopLevel: 1  # used by the formatter of today's language only
```
