# The runtime on Isoline

[Isoline](https://github.com/contour-terminal/isoline) is to replace CoreVM. Until then `endo` contains it only if
it is configured with `-DENDO_ISOLINE_SHELL=ON`; the default is `OFF`. Such a build has one hidden command more:

```bash
endo --engine=isoline FILE ARGUMENTS
```

It reads a program in the strict language, checks it, compiles it, runs it and ends with its exit code. Errors go to
standard error, one in each line, as `file:line:column: message`. A file whose name ends with `.tree` has a
[typed tree](typed-tree.md) in its text form instead.

Not every program in the strict language can be compiled yet. Such a program does not run; the message says which part of
the language is "not supported yet". `src/program` joins the steps: `compile()` makes a program of a source file and the
modules it imports, and `run()` runs it in a session.

The program gets the environment variables, the working directory and the standard streams of `endo`, so a variable that
it sets with `Env.set` reaches the programs it starts. One thing is missing so far: Ctrl-C ends `endo` at once, without
cleanup.

## The library written in Endo

`map`, `Option.bind` and other functions are written in Endo, in `src/runtime/library/Prelude.endo` and `Seq.endo`. Each
file becomes a module, `library/Prelude` and `library/Seq`, and a program that uses one of its functions imports it. A
program that uses none does not need the modules.

`LibraryModules` in `src/program/Library.hpp` is where the compiled modules come from. For now that is `LibraryCompiler`:
it compiles a module when a program of the process needs it for the first time. The sessions of a process share the module
and its machine code.

## Tests

`endo-test` runs a file with `# mode: check` or `# mode: isoline` on Isoline, so this runs the programs of `tests-strict/`:

```bash
endo-test --dir tests-strict
```

A program that cannot be compiled yet is skipped, never passed, and has to be listed in the `skipped.txt` of its folder.
At the end, the skipped ones are counted by reason. The directives `# mock-clipboard`, `# expect-clipboard…`, `#
unused-detection` and `# session-separator` are not supported in this mode; a file with one of them is skipped, too.

Some directives mean something else here, or are only here:

| Directive | Meaning in this mode |
|---|---|
| `# mock-system: structured` | `ls` and `File` see only the three files of the mode `structured`, in `/tmp`, which is also the home directory, and `ps` its three processes. `Process.kill` sends nothing. |
| `# mock-which: NAME=PATH` | With at least one of them, a search by name finds only these programs. |
| `# mock-env: NAME=VALUE` | Set in addition to `PATH`, also for the programs that the test starts. Without one for `HOME`, the home directory is an empty one of the test. |
| `# only-on: posix` | Skipped on Windows, or with `windows` everywhere else. The skip lists do not have such a test. |
| `# session-file: KIND` | The test counts as a file of the user's session: `init` as `init.endo`, `directory-config` as `.local-env.endo`, and `completer` as a file in a folder `completers`. Without it, a test is a script. |
| `# aux-file: NAME` | A file in the working directory, which is deleted after the test. The main file imports modules from there. |
| `# source-file: PATH` | The test continues this file, as one program. Their `uses` lines are joined. |
| `# expect-warning: TEXT` | A warning that the checker has to give. With `-v`, endo-test shows those that a test does not expect. |
| `# expect-follow-on-error: TEXT` | As `# expect-error:`, for one that only follows from another error. |
| `# expect-expr: EXPR` | In the strict language, for example `(parseI64 _ ?\| 0) > 0`. |

## What it costs

These are first numbers. They were taken on 2026-12-23 on an Apple M1 Max with macOS 26.5.1, with Homebrew's Clang
23.1.6, the preset `clang-release`, without the agent and without binaryen, and Isoline at `d9ba66bafa02`. The machine
was busy with other work (load average between 55 and 70 on 10 cores), so each time is the smallest of many runs, and
the runs of all rows took turns. x86-64, Linux and Windows have not been measured.

### Size

| `endo` | As built | After `strip -x` |
|---|---|---|
| without Isoline | 10,832,360 bytes | 9,240,080 bytes |
| with Isoline | 20,932,184 bytes | 14,795,984 bytes |

### From the start of the process to its end

The smallest of 600 runs:

| Command | Time |
|---|---|
| `/usr/bin/true`, for comparison | 2.6 ms |
| `endo -c ""`, without Isoline | 16.9 ms |
| `endo -c ""`, with Isoline | 16.9 ms |
| `endo --engine=isoline` with an empty tree | 47.5 ms |
| `endo --engine=isoline` with `& echo hello \| cat` | 48.8 ms |

- So a start takes about 31 ms longer than today. The limit is 20 ms.
- Standard input was not a terminal. Then `endo -c ""` starts the shell, says that interactive mode needs a terminal,
  and ends with exit code 1.
- `endo --builtin true` cannot be measured yet: endo does not know the option.
- `endo --engine=isoline` does not create today's shell object, which `endo -c ""` does.

### The steps

Measured inside the process by `endo-startup-benchmark` (`src/codegen/benchmark/`), which links only the code generator
and the runtime, and gives programs neither the library nor commands. The tree is empty; the smallest of 200 runs. An
engine is chosen for a whole session: a store refuses modules of another engine, so the runtime module cannot be
interpreted while programs are compiled.

| Step | Compiled | Interpreter |
|---|---|---|
| Load the runtime module (18,176 bytes) | 29.3 ms | 0.9 ms |
| Make a session | 0.4 ms | 0.4 ms |
| Read and validate the tree | 0.05 ms | 0.05 ms |
| Generate code | 0.3 ms | 0.3 ms |
| Load and run the program | 0.07 ms | 0.01 ms |
| The whole process | 41.2 ms | 12.0 ms |

The time to compile the runtime module grows with it: when it had 11,442 bytes, earlier on the same day, it took 18.5 ms.
That was with Isoline at `16bb7f7cf020`.

How fast programs run on either engine is not part of these numbers.

To repeat them, configure with `-DENDO_ISOLINE_SHELL=ON`, build the target `endo-startup-benchmark` and run it often:

```bash
endo-startup-benchmark compiled src/codegen/benchmark/empty.tree
endo-startup-benchmark interpreter src/codegen/benchmark/empty.tree
```

### Exported symbols on macOS

By default an executable exports the inline functions of C++ as weak symbols, and the dynamic loader looks each of them
up in every loaded library. With Isoline that made every start of `endo` slower, also `endo --version`: 30.9 ms instead
of 14.2 ms with the linker option `-no_exported_symbols`. Without Isoline it took 14.9 ms in the same measurement, the
smallest of 20 runs. So whatever links `endo-runtime` on macOS is linked with `-no_exported_symbols`.
Without Isoline `endo` still exports them. The option would save it 1.2 ms (12.2 ms to 11.0 ms, the smallest of 60 runs).

## Signing on macOS

Isoline needs the entitlement `com.apple.security.cs.allow-jit` in a program that is signed with the hardened runtime.
Endo is not: neither the build nor the workflows sign it, and the linker's own ad hoc signature does not switch the
hardened runtime on. So there is no entitlements file. Whoever adds signing has to add the entitlement.
