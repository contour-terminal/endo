# The runtime on Isoline

[Isoline](https://github.com/contour-terminal/isoline) is to replace CoreVM. Until then `endo` contains it only if
it is configured with `-DENDO_ISOLINE_SHELL=ON`; the default is `OFF`. Such a build has one hidden command more:

```bash
endo --engine=isoline FILE.tree
```

It reads a [typed tree](typed-tree.md) in its text form, compiles it, runs it and ends with its exit code.

## What it costs

These are first numbers. They were taken on 2026-12-23 on an Apple M1 Max with macOS 26.5.1, with Homebrew's Clang
23.1.6, the preset `clang-release`, without the agent and without binaryen, and Isoline at `16bb7f7cf020`. The machine
was busy with other work (load average about 40 on 10 cores), so each time is the smallest of 200 runs. The runs of
all rows took turns. x86-64, Linux and Windows have not been measured.

### Size

| `endo` | As built | After `strip -x` |
|---|---|---|
| without Isoline | 10,687,208 bytes | 9,126,432 bytes |
| with Isoline | 19,076,616 bytes | 14,065,488 bytes |

### From the start of the process to its end

| Command | Time |
|---|---|
| `/usr/bin/true`, for comparison | 2.4 ms |
| `endo -c ""`, without Isoline | 15.2 ms |
| `endo -c ""`, with Isoline | 14.2 ms |
| `endo -c 'println "hello"'`, without Isoline | 15.4 ms |
| `endo -c 'println "hello"'`, with Isoline | 14.5 ms |
| `endo --engine=isoline` with an empty tree | 32.7 ms |
| `endo --engine=isoline` with a tree that prints a line | 33.0 ms |

- Standard input was not a terminal. Then `endo -c ""` starts the shell, says that interactive mode needs a terminal,
  and ends with exit code 1.
- `endo --engine=isoline` does not create today's shell object, which every other command in the table does.
- `endo` with Isoline is faster than without it at the same command because of the linker option below. That option
  makes `endo` without Isoline faster, too: `endo --version` takes 11.0 ms instead of 12.2 ms, the smallest of 60 runs.
  It is not used there yet.

### The steps

Measured inside the process by `endo-startup-benchmark` (`src/codegen/benchmark/`), which links only the code generator
and the runtime. The tree prints a line. An engine is chosen for a whole session: a store refuses modules of another
engine, so the runtime module cannot be interpreted while programs are compiled.

| Step | Compiled | Interpreter |
|---|---|---|
| Load the runtime module (11,442 bytes) | 18.46 ms | 0.63 ms |
| Make a session | 0.20 ms | 0.18 ms |
| Read and validate the tree | 0.06 ms | 0.05 ms |
| Generate code | 0.23 ms | 0.22 ms |
| Load and run the program | 0.17 ms | 0.04 ms |
| The whole process | 30.7 ms | 12.1 ms |

How fast programs run on either engine is not part of these numbers.

To repeat them, configure with `-DENDO_ISOLINE_SHELL=ON`, build the target `endo-startup-benchmark` and run it often:

```bash
endo-startup-benchmark compiled src/codegen/benchmark/line.tree
endo-startup-benchmark interpreter src/codegen/benchmark/line.tree
```

### Exported symbols on macOS

By default an executable exports the inline functions of C++ as weak symbols, and the dynamic loader looks each of them
up in every loaded library. With Isoline that made every start of `endo` slower, also `endo --version`: 30.9 ms instead
of 14.2 ms, the smallest of 20 runs. So whatever links `endo-runtime` on macOS is linked with `-no_exported_symbols`.

## Signing on macOS

Isoline needs the entitlement `com.apple.security.cs.allow-jit` in a program that is signed with the hardened runtime.
Endo is not: neither the build nor the workflows sign it, and the linker's own ad hoc signature does not switch the
hardened runtime on. So there is no entitlements file. Whoever adds signing has to add the entitlement.
