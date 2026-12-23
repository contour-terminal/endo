# Tests in the strict language

A first set of programs in the strict language, converted from `tests/`, `examples/` and `data/completers/`. The
rules are in the [design](../docs/superpowers/specs/2026-12-22-strict-verified-language-design.md), section "The
language". How values are printed is in [the typed tree](../docs/internals/typed-tree.md), section "Meaning".

For now, only the test `Corpus_test.cpp` in `src/frontend/syntax/` reads these files: each must parse without a
message. Nothing checks their types or runs them yet. `endo-test` learns `# mode: check` later. Today's `endo` cannot
read these files, so `endo format` skips the folder in CI.

## Adding a file

- Begin with the directives, as in `tests/`, with `# mode: check`. State the output with `# expect:`.
- Declare the effects of the top-level code with `uses`.
- File names begin with a lower-case letter. A name with an upper-case letter is a module.
- Do not depend on time, user, folder or network. The completers and `examples/fetch.endo`, which is skipped, are the
  exceptions. `examples/file_io.endo` writes a file to `/tmp` and deletes it again.

## What changed in the conversion

| Before | Here |
|---|---|
| `int`, `float`, `string` | `i64`, `f64`, `str` |
| `print 4.0` prints `4` | prints `4.0` |
| strings inside a record are printed without quotes | with quotes |
| `Circle(radius: 42)` as the output for a named field | `Circle 42` |
| a bare value as a statement | `println` |
| `1 + 2.5` | `f64 n + 2.5` |
| `"pi=" + 3.14` | `$"pi={3.14}"` |
| `None`, `Ok 5` or `Error 99` whose other type is open | a type annotation |
| `c.radius` where another case has no such field | the other case has the field too |
| `let f () = & cmd`, whose output is captured | `let f () = (& cmd)` |

Whole-number arithmetic must stay in range. Where that does not follow from the program itself, these files use:

- `checkedAdd`, `checkedMul` and so on for accumulators, which makes the result an `option`;
- `requires` where a bound is natural, and always where a recursion counts down to 0;
- `bigint` for functions that are passed on, composed or applied in part, since the receiver does not know their
  conditions;
- `f64` for lambdas with `_`, which have no place for a condition.

Some tests that only checked that code compiles now print a value.

## What was left out

From `arithmetic`, `basics`, `let-in`, `match`, `patterns`, `records`, `recursion` and `ref`, all files in mode
`execute` were converted, except these:

| File | Why |
|---|---|
| `arithmetic/binary_comparison_string_vs_bool` | compares a string with a boolean, which is a type error now |
| `patterns/match_bare_tuple_with_which` | runs programs, and needs a mock of `which` |
| `ref/ref_pattern_error` | expects an error for matching a `ref` with `_`; the strict language has no such rule |
| `ref/ref_value_assign_error` | expects a syntax error for `r.value <- 42`, which the strict parser reads |

Files in mode `ir-only` in these folders were not converted. They check today's code generator, and most have a
counterpart that runs.

From `functions`, `lambdas`, `lists` and `types`, at most 10 files each were chosen, so that each feature appears
once. Some of them combine several small tests. Not converted there:

- `let passthrough`, which is removed;
- calls without `()`, definitions across prompts, and data from `ps` in mode `structured`, which belong to the prompt
  or to the machine; `lambdas/placeholder_field_access` uses a list of records instead;
- tests that expect an error, since the checker with its messages does not exist yet;
- tests of the difference between inlined and compiled functions, which the strict language does not have.

From `examples/` and `data/completers/`, every file was converted. In them:

- `examples/calculator.endo`: a division by zero gives "no result" instead of 0.
- `examples/tuples.endo`: `fst` of a tuple with three elements became `.fst`, since a function for pairs does not accept
  it. Several values in the output differ from what today's `endo` prints, because it prints wrong ones, such as 2 for
  the first element of `(10, 20)`.
- `examples/union_fields.endo`: `sq.side`, `tri.base` and `tri.height` are gone, since not every case has these fields.
- `completers/`: `_ssh_hosts.endo` became the module `SshHosts.endo`, which reads the file instead of running `grep`.
  Plain strings became `Completion.entry`, since a list has one element type.
