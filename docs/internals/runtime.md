# The runtime on Isoline

[Isoline](https://github.com/contour-terminal/isoline) is to replace CoreVM. Until then `endo` contains it only if
it is configured with `-DENDO_ISOLINE_SHELL=ON`; the default is `OFF`. Such a build has one hidden command more:

```bash
endo --engine=isoline FILE.tree ARGUMENTS
```

It reads a [typed tree](typed-tree.md) in its text form, compiles it, runs it and ends with its exit code.

The program gets the environment variables, the working directory and the standard streams of `endo`, so a variable that
it sets with `Env.set` reaches the programs it starts. Ctrl-C stops it as the [typed tree](typed-tree.md#meaning)
describes: its cleanup runs, and `endo` ends with exit code 130. If `endo` was started with `SIGINT` ignored, as by
`endo --engine=isoline FILE &` in `sh`, it stays so.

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

### Memory of a prompt

Modules are never unloaded, so every command typed at a prompt costs memory until the shell ends. Measured on
2026-12-23 on the machine above, again a busy one, by `endo-prompt-benchmark` (`src/codegen/benchmark/`), which links
only the code generator and the runtime. `print` is a command like `println (1 + 1)`. `define` defines a value and a
function that use those of the command before. The table has the peak memory footprint that `/usr/bin/time -l` reports,
the largest of three runs, which differ by less than 1 %:

| Session | Compiled | Interpreter |
|---|---|---|
| new | 8.7 MB | 8.7 MB |
| after 10,000 times `print` | 268.3 MB | 91.9 MB |
| after 10,000 times `define` | 332.5 MB | 149.2 MB |

- MB is 1,000,000 bytes. So a compiled command costs 26 kB if it only prints and 32 kB if it defines something.
- The memory grows evenly: 20,000 times `define` needed 660.7 MB.
- The design allows 256 MB for 10,000 trivial commands. `print` needs 259.6 MB when compiled, which is 247.6 MiB.
- From the text of the tree to its end, a `print` took 0.2 to 0.3 ms on average, a `define` 0.6 to 1.1 ms.

To repeat it, build the target `endo-prompt-benchmark` and run, on macOS:

```bash
/usr/bin/time -l endo-prompt-benchmark compiled print 10000
```

### Values of a prompt

Every instance lives as long as its session, and so does what its top-level values refer to. The heap for strings, lists
and other objects may reserve 1 GiB. The collector copies between two halves, so a prompt can hold at most 512 MiB of
values at once. Past that a command ends with `out of memory`, and the shell goes on. Code and modules are not part of
this limit.

Three things keep values from piling up:

- A value without `outlivesCommand` is cleared when its command has ended, however it did.
- `Session::release()` clears values that the front end says nothing can use any more, such as an `x` that a later `x`
  hides. Functions count as users, and so do lambdas, `lazy` and `seq` in other values, and the functions given to
  the shell: to complete arguments, or as one of its properties. A released value that is read all the same fails a check.
- Constant strings and bigints that a command has evaluated stay, since functions may need them again. So to release
  the `x` of `let x = "text"` frees nothing.

Resources of a `let use` that outlive their command are never released, only closed.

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
