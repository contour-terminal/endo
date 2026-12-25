# The runtime on Isoline

[Isoline](https://github.com/contour-terminal/isoline) runs all programs of Endo. `endo FILE ARGUMENTS` reads a program, checks it, compiles it, runs it and ends with its exit code. Errors go to
standard error, one in each line, as `file:line:column: message`. A file whose name ends with `.tree` has a
[typed tree](typed-tree.md) in its text form instead.

Not every program can be compiled yet. Such a program does not run; the message says which part of
the language is "not supported yet". `src/program` joins the steps: `compile()` makes a program of a source file and the
modules it imports, and `run()` runs it in a session.

The program gets the environment variables, the working directory and the standard streams of `endo`, so a variable that
it sets with `Env.set` reaches the programs it starts. Ctrl-C stops it as the [typed tree](typed-tree.md#meaning)
describes: its cleanup runs, and `endo` ends with exit code 130. If `endo` was started with `SIGINT` ignored, as by
`endo FILE &` in `sh`, it stays so.

## The runtime module as machine code

To compile the runtime module takes longer than all the rest of a start. So the build tool `endo-precompile` compiles it
when endo is built, and the object of Isoline that it writes becomes part of endo. Loading it checks the header and
the structure of the object, but not the machine code itself, which is trusted as much as the rest of endo. endo
compiles the module itself, as its source is in the object as well, if

- endo was cross-compiled, since the tool compiles only for the kind of machine it runs on,
- the machine that built endo lacks one of the CPU features below, or Isoline could not compile on it; the build then
  prints a warning,
- or Isoline refuses to load the object.

Isoline links only modules that were compiled with the same CPU features. As those of the runtime module are fixed when
endo is built, they hold for users' programs as well: on x86-64 SSSE3, SSE4.1, SSE4.2 and POPCNT (x86-64-v2), on arm64
only the base.

An x86-64 processor below x86-64-v2 falls back, without a message. `endo` asks the processor for its features before it
loads anything, and lets Isoline compile for just those. Isoline then refuses the object, which was compiled for others,
and never runs code from it. So programs work, but each start takes as long as without the object. This follows from the
code; a test shows on other machines that Isoline refuses an object with other features, but nobody has tried such a
processor.

What that costs programs:

- On arm64, Isoline's compiler knows two features more. LSE is for atomic operations, which endo's code does not have;
  CSSC is for counting bits, and an M1 does not have it. A loop with 300 million steps took 0.72 s with the fixed
  features and 0.74 s with those of the machine, which is within the noise.
- On x86-64, nothing was measured. In Isoline's table of instructions, the only ones for numbers that need more than
  x86-64-v2 count zero bits (LZCNT, BMI1) or multiply to 128 bits (BMI2). endo generates none of these operations. The
  others are for vectors, which it does not use either.

## The library written in Endo

`map`, `Option.bind` and other functions are written in Endo, in `src/runtime/library/Prelude.endo` and `Seq.endo`. Each
file becomes a module, `library/Prelude` and `library/Seq`, and a program that uses one of its functions imports it. A
program that uses none does not need the modules.

`LibraryModules` in `src/program/Library.hpp` is where the compiled modules come from. That is `EmbeddedLibrary`: the
build tool `endo-precompile-library` compiles the library and writes the modules and their machine code as C++ source,
which becomes part of `endo`. The rules for the CPU are those of the runtime module. If the machine code is missing or
does not fit, `endo` makes it from the embedded WebAssembly when a program needs it. A cross-compiled `endo` has neither;
there `LibraryCompiler` compiles a module when a program of the process needs it for the first time. The sessions of a
process share the modules and their machine code.

The same tool first proves the library with Z3, as `endo check --prove` does for a program: no check in it can fail,
and each function ends unless it says `uses diverge`, as those for an endless `seq` do. A place that is not proven
fails the build. So the compiled library has no checks, and what a function `ensures` costs nothing, not even a tail
call. A library file cannot have an `assume`, and only its private functions can have a `requires`, as nothing tells
programs about it. The proof trusts that natives such as `length` do what the verifier says about them, see
`meaningOf()` in `src/verifier/Questions.cpp`. A cross-compiled `endo` relies on the proofs of the other builds, since
all have the same library.

What that saves, measured on 2026-12-23 on the Apple M1 Max from below, with a load average between 80 and 100, as the
smallest of 300 runs that took turns:

| `endo` with | Library embedded | Library compiled at the start |
|---|---|---|
| `println 1` | 26.3 ms | 25.9 ms |
| `println ([1; 2; 3] \|> map (fun x -> x + 1))` | 28.5 ms | 44.3 ms |

The embedded library makes `endo` 0.2 MB larger. When this was measured, the front end also checked the source of the
library at every start, in both columns, to know what its functions need of their type variables, such as `'a: ordered`
for `sort`. Now the build tool `endo-write-catalogue` does that, and writes the types, effects and limits of all
functions as tables of constants, so that `endo` does not read the library at all when it starts. It only parses the few
declarations of types. A mistake in the library, or a function whose limits are not known, fails the build, and a test
compares the tables with the library.

## Tests

`endo-test` runs a file with `# mode: check` or `# mode: isoline` on Isoline, so this runs the programs of `tests/`:

```bash
endo-test --dir tests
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
| `# expect-expr: EXPR` | For example `(parseI64 _ ?\| 0) > 0`. |

## What it costs

These are first numbers. They were taken on 2026-12-23 on an Apple M1 Max with macOS 26.5.1, with Homebrew's Clang
23.1.6, the preset `clang-release`, without the agent and without binaryen, and Isoline at `02f4df4cf`. endo uses
`7ce85274e` since, which adds an interface for debuggers and whose compiler keeps values in memory differently when it
runs out of registers; these tables were not measured again with it. The machine was busy with
other work (load average between 50 and 60 on 10 cores), so each time is the smallest of many runs, and the runs of all
rows took turns. x86-64, Linux and Windows have not been measured.

### Size

| `endo` | As built | After `strip -x` |
|---|---|---|
| without Isoline | 10,832,360 bytes | 9,240,080 bytes |
| with Isoline | 21,168,728 bytes | 15,027,200 bytes |

### From the start of the process to its end

The smallest of 600 runs:

| Command | Time | If the runtime module is compiled at the start |
|---|---|---|
| `/usr/bin/true`, for comparison | 2.7 ms | |
| `endo -c ""`, without Isoline | 16.9 ms | |
| `endo` with an empty tree | 18.2 ms | 45.2 ms |
| `endo` with `& echo hello \| cat` | 19.7 ms | 48.6 ms |

- Standard input was not a terminal. Then `endo -c ""` starts the shell, says that interactive mode needs a terminal,
  and ends with exit code 1.
- `endo -c ""` of an `endo` with Isoline was measured later, on a busier machine (load average about 100), and is not
  slower: 17.4 ms, against 18.7 ms without Isoline in the same measurement. An empty tree took 17.9 ms there and
  `& echo hello | cat` 20.9 ms. That Isoline was at `9a137c496`.
- `endo --builtin echo hello`, which runs a built-in command in a process of its own, takes 16.3 ms with Isoline. That was
  measured later, on a busier machine (load average about 120), where `endo -c ""` took 17.1 ms. There is no built-in
  command `true`.
- `endo` does not create today's shell object, which `endo -c ""` does.

### The steps

Measured inside the process by `endo-startup-benchmark` (`src/codegen/benchmark/`), which links only the code generator
and the runtime, and gives programs neither the library nor commands. The tree is empty; the smallest of 200 runs. An
engine is chosen for a whole session: a store refuses modules of another engine, so the runtime module cannot be
interpreted while programs are compiled.

| Step | Compiled | Interpreter |
|---|---|---|
| Load the runtime module (18,176 bytes) | 1.0 ms | 0.9 ms |
| Make a session | 0.4 ms | 0.4 ms |
| Read and validate the tree | 0.05 ms | 0.05 ms |
| Generate code | 0.3 ms | 0.3 ms |
| Load and run the program | 0.2 ms | 0.01 ms |
| The whole process | 12.9 ms | 11.6 ms |

Without machine code in endo, the first step took 29.3 ms with the compiled engine. The object has about 230 KB.

How fast programs run on either engine is not part of these numbers.

To repeat them, build the target `endo-startup-benchmark` and run it often:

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
