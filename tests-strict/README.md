# Tests in the strict language

A first set of programs in the strict language, most of them converted from `tests/`, `examples/` and
`data/completers/`. The rules are in the
[design](../docs/superpowers/specs/2026-12-22-strict-verified-language-design.md), section "The language".
How values are printed is in [the typed tree](../docs/internals/typed-tree.md), section "Meaning".

`endo-test --dir tests-strict` runs them on Isoline, and CTest does so in CI. A program that uses what cannot be compiled
yet is skipped, and counted by reason at the end; see [the runtime](../docs/internals/runtime.md), section "Tests".

The tests `syntax/Corpus_test.cpp`, `check/Resolver_test.cpp` and `check/Program_test.cpp` in `src/frontend/` read these
files too, but not those that only endo-test can put together (see `syntax/TestCorpus.hpp`): each must parse, its names
must refer to something, and its types must fit, also those of the modules that it imports, unless it states an error. A
new program with a mistake in a name also goes into the list in `Resolver_test.cpp`. Today's `endo` cannot read these
files, so `endo format` skips the folder in CI.

## Adding a file

- Begin with the directives, as in `tests/`, with `# mode: check`. State the output with `# expect:`.
- A program with a mistake goes into `errors/`. It has one mistake, and states a part of the message instead of the
  output: with `# expect-error:` if the checker finds the mistake, so that the program parses, and with
  `# expect-parse-error:` if the parser does. The messages of the checker are those of the
  [plan](../docs/superpowers/plans/2026-12-22-strict-front-end-1-1.md), Tasks 10 to 12.
- Every error has to be expected. One that only follows from another error, which the front end should not report, is
  stated with `# expect-follow-on-error:`.
- Without any expectation, a program must not print anything.
- A program that cannot be compiled yet is listed in the file `skipped.txt` of its folder; the tests
  `endo-test-strict-…` fail if one is skipped without that, or runs although it is listed. `endo-test --dir tests-strict
  --write-skipped` writes the lists anew. Look at the difference before you commit it: a new line can also mean that
  something broke.
- Declare the effects of the top-level code with `uses`.
- A test is a script. With `# session-file: init`, `directory-config` or `completer` it counts as a file of the
  user's session, which can use the properties of the shell.
- The files in `docs/` are the samples of the pages in `docs/strict/language/`, which show everything behind the
  directives. Change both together. A line with `# =>` there repeats an `# expect:` line.
- File names begin with a lower-case letter. A name with an upper-case letter is a module.
- Do not depend on time, user, folder or network. `completers/` and `examples/fetch.endo`, which is skipped, are the
  exceptions. A test runs in an empty folder of its own, where it can write files.
- A test that needs a program such as `/bin/echo` has `# only-on: posix`. Windows skips it, without an entry in
  `skipped.txt`.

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

`recursion/exec_rec_non_tail_error` became `recursion/exec_rec_non_tail`, since it expects a value and no error.

From `functions`, `lambdas`, `lists` and `types`, a selection of at most 10 files each was converted. It does not cover
every feature, and some features appear more than once. Some files combine several small tests. Added to it later:

- in `lists/`, one file for each of the functions `reduce`, `find`, `exists`, `forall`, `sort`, `sortBy`, `distinct`,
  `reverse`, `take`, `drop`, `zip`, `flatten`, `nth`, `last`, `replicate`, `tail` and `isEmpty`, each with an edge case
  such as an empty list; `lists/list_groupBy_pipeline` has one now too;
- `types/timespan_print`, `types/try_with_option` and `functions/variadic_fixed_arguments_only`;
- `lists/list_fold`, `lists/list_fold_pipeline`, `lists/list_sort_nan`, `lists/char_range_edges`, `arithmetic/checked_mod`,
  `arithmetic/try_bigint`, `arithmetic/max_min_abs` and the folder `stdlib/`: the order of arguments and the edge cases
  of built-in functions, as `src/runtime/library/` states them. Some differ from what today's `endo` does, for example `File.readLine` and
  `Json.query`, which return a `result`.

Not converted from these folders:

- `let passthrough`, which is removed;
- calls without `()`, definitions across prompts, and data from `ps` in mode `structured`, which belong to the prompt
  or to the machine; `lambdas/placeholder_field_access` uses a list of records instead;
- tests that expect an error; `errors/` has new programs for the errors of the strict checker instead;
- tests of the difference between inlined and compiled functions, which the strict language does not have.

From `examples/` and `data/completers/`, every file was converted. In them:

The programs themselves are in `data/strict/`, as they are shipped. The files in `examples/` and in the folders of
`completers/` load them with `# source-file:`, so what users get is what is tested. `clauses/` has the forms of five
examples with `requires`, `decreases` and `where`, which are not shipped as long as clauses are not supported.

- `examples/calculator.endo`: a division by zero gives "no result" instead of 0.
- `examples/tuples.endo`: `fst` of a tuple with three elements became `.fst`, since a function for pairs does not accept
  it. Several values in the output differ from what today's `endo` prints, because it prints wrong ones, such as 2 for
  the first element of `(10, 20)`.
- `examples/union_fields.endo`: `sq.side`, `tri.base` and `tri.height` are gone, since not every case has these fields.
- `completers/`: `_ssh_hosts.endo` became the module `SshHosts.endo`, which reads the file instead of running `grep`.
  Plain strings became `Completion.entry`, since a list has one element type.
