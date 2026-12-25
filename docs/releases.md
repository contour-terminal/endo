---
title: Releases
description: Endo release history and installation instructions.
---

# Releases

## Changelog

### 0.3.0 -- The New Language (not released yet)

Endo has a new language, and files for older versions need changes.
[Moving to the New Language](migration.md) lists them, and tells how to stay with the old language.

**Language & Runtime**

- Names and types of a file are checked before anything of it runs; a faulty statement of `init.endo` is left out
- Programs are compiled to WebAssembly and run by [Isoline](https://github.com/contour-terminal/isoline)
- `endo check` checks files without running them
- The [playground](playground.md) on the website runs programs in one file
- Commands in files begin with `&`; one that fails ends the script unless it is handled
- Files say what they do, as in `uses console, fs.read`, and so do functions that other files can use. A script that does
  more than its `uses` line says does not run; `endo check --fix` writes what is missing
- A directory config (`.local-env.endo`) without a right `uses` line does not run any more. Run `endo check --fix` on it,
  look at the change, and allow it again with `dirconfig allow`. In `init.endo` and files that it sources, a missing line
  is a warning, and they run
- Functions, loops and types can have [contracts](language/contracts.md). They are checked while a program runs, and
  `endo check --prove` proves that no check can fail
- **`endo FILE` runs a file only if all of it is proven**: that no number gets too large, no index is wrong, and
  everything ends. A file with the line `without proof` runs with its checks as before, and so does any file with
  `endo --unproven FILE`. The prompt and `init.endo` need no proof. The program computes the proven checks all the same,
  unless `--omit-proven-checks` leaves them out
- **Values can have [one owner](language/ownership.md)**: with `own type`, a value is closed once, at the end of its
  name, and using it after it was handed over is an error before the program runs. `f (mut x)` lends `x` for a change,
  and a `Buffer` holds elements that change in place
- Types can [depend on values](language/contracts.md#types-that-depend-on-values): `Vec<str, 'n>` is a list with `'n`
  elements, and `Index<3>` a number below 3. Conditions can also stand [inside of `option`, `result` and
  tuples](language/contracts.md#inside-of-other-types), and [say what a function gets](language/contracts.md#what-a-function-gets)
- **[Threads](language/threads.md)**: `Thread.map`, `Thread.each` and `Thread.both` use all processors, and a `Lock`
  guards what threads change together. A data race cannot be written, and locks are taken in the order of their levels
- An operation on floating point numbers whose result is not a number, such as `0.0 / 0.0`, stops the program
- A loop or recursion that nothing shows to end needs `decreases …` or `uses diverge`. Simple ones are found by the proof

**Editors**

- The [language server](language-server.md) is a new one on the new front end, with all that the old one had. References,
  rename, symbols and the call hierarchy also look at files that are not open
- A rename is refused if anything would mean something else with the new name

**Shell**

- A line is checked as a whole before anything of it runs
- A WebAssembly file for WASI 0.3 is a command like any other program: `./tool.wasm`, or its name if it is in `PATH`. It
  may use no files, variables or network unless `endo wasm run` allows it, see
  [WebAssembly Programs](shell/webassembly-programs.md)
- Here-documents (`<<EOF`) work at the prompt. The text starts in the next line, so the line of `<<EOF` can only go on
  with more of the command line
- Ctrl+C at the prompt gives up the line, also one over several lines
- `exit` and Ctrl+D warn once if a job is stopped
- What is typed while a command runs is there at the next prompt
- Times that the prompt shows on a terminal are local times
- Closing the terminal window ends background jobs
- On Windows, `~` follows `HOME`, which the shell sets if it is not set
- Programs start faster on macOS if the limit of open files is high

**In editors**

- `endo --dap` stops scripts at a line, steps through them and shows their variables, see [Debugging](debugging.md)

**Not available for now**

- Compiling to WebAssembly files (`endo -o`), and tables from the output of external commands
- Process substitution (`<(…)`, `>(…)`)
- In editors: everything but error messages, hover, completion, go to definition, formatting and debugging
- In builds with the experimental AI agent: MCP servers, and settings of the agent in `init.endo`

### 0.2 -- The Old Language (not released, branch `release/0.2`)

For those who cannot change their files yet. There is no package; [Moving to the New
Language](migration.md#staying-with-the-old-language) tells how to build it. New since 0.1.0:

- `clip` copies to the clipboard through the terminal
- `& { NAME = value } cmd` sets environment variables for one command
- Paths in the prompt and in the output of `ls`, `find` and `grep` can be clicked, in terminals that support it
- `endo -o` compiles a script to WebAssembly
- The AI agent is only in builds that ask for it (`ENDO_ENABLE_AGENT`)

### 0.1.0 -- Initial Public Release

**Language & Runtime**

- F#-inspired functional syntax: let bindings, lambdas, pattern matching, pipe operators
- Hindley-Milner type inference (Algorithm W) with optional annotations
- Algebraic data types: records, discriminated unions, tuples
- Result/Option types with `?` propagation and `try-with`/`try-finally`
- Lazy evaluation: `lazy expr`, `force`, `seq { yield ... }` sequences
- Module system with `import`/`open`, standard library, user modules
- Ref cells (`ref`, `.value`, `<-`) with GC write barrier
- Indirect function calls, partial application, closures, mutual recursion
- Mark-and-sweep garbage collector with slab-allocated object pool

**Shell**

- Bash-compatible command execution: pipes, redirects, job control, globbing
- 60+ inline builtins: file ops, text processing, networking, process management
- Structured output: `ls`, `ps`, `jobs` return typed records
- Output recognition files (`.endo-output.yml`) for external command output
- Scoped resource management (`let use`) with auto-dispose
- `history` (list, search, clear) and `source` builtins
- `tail -f` follow mode for files and stdin

**Interactive UX**

- Multiline editor with undo/redo, clipboard (OSC 52), mouse support
- Fish-style ghost text suggestions from persistent history
- Context-aware tab completion (commands, files, variables, git, modules)
- Command palette (Ctrl+Shift+P) with fuzzy search
- Configurable prompt with 10 presets
- Kitty keyboard protocol support

**IDE Integration**

- Full LSP server: hover, completions, go-to-definition, find references, rename,
  semantic tokens, signature help, formatting, code actions, inlay hints, call hierarchy
- Source formatter (`endo format`) with idempotent round-trip
- Debug Adapter Protocol (DAP) scaffolding

**Cross-Platform**

- Linux, macOS, and Windows support
- Platform abstraction layer for processes, pipes, TTY

---

## Installation

### Build from Source

The recommended way to obtain Endo today is to build from the Git repository:

```bash
git clone https://github.com/contour-terminal/endo.git
cd endo
cmake --preset clang-release
cmake --build --preset clang-release
sudo cmake --install build/clang-release
```

See the [Getting Started](getting-started.md) guide for detailed prerequisites and build
instructions.

On Linux, installing (from source or from the `.deb`/`.rpm`) also adds a desktop entry and
the Endo icon to the freedesktop icon theme, so Endo shows up in application menus and
launchers and opens in your terminal emulator.

### Licences of the Libraries

Every package has the licence of Endo and a file `THIRD-PARTY-NOTICES.txt` with those of the libraries that Endo
contains or comes with. It is in `share/doc/endo` below the folder where Endo is installed, so in
`/usr/share/doc/endo` with the `.deb`. For the Linux executable that is offered without a package, the file lies beside
it on the release page, and the `.tar.gz` contains both.

### Windows Installer (.msi)

Windows releases ship as an `.msi` installer. It installs Endo into a version-specific
directory under `C:\Program Files\Endo\` (for example `C:\Program Files\Endo\1.2.3\`) and
adds that version's `bin` directory to the system `PATH`.

Because each version installs side by side in its own directory, **you can upgrade or
reinstall while Endo is still running** -- the installer never replaces the locked,
in-use binary, so it does not ask you to close running `endo.exe` processes or force a
reboot. Running sessions keep working; you decide when to restart them. After an upgrade,
the new version's `bin` is placed first on `PATH`, so `endo` resolves to the newest
version, and the previous version's files are removed automatically (on the next reboot if
it was still in use). See
[Platform Differences](shell/platform-differences.md#windows) for setup details.

#### Configuring a terminal to launch Endo

The version-specific directory means an absolute path such as
`C:\Program Files\Endo\1.2.3\bin\endo.exe` goes stale on the next upgrade. Use the
`latest` link the installer maintains beside the version directories instead:

```
C:\Program Files\Endo\latest\bin\endo.exe
```

It is a directory junction, repointed at the version being installed on every install and
removed on uninstall, so a terminal profile configured against it keeps working across
upgrades. Windows Terminal needs this: it does not resolve a bare `endo.exe` through
`PATH`. Anything that *does* resolve through `PATH` — a login shell, `cmd`, PowerShell —
can simply use `endo`, since the installer puts the current version's `bin` first on the
system `PATH`.

If you are upgrading from a pre-`.msi` Endo that was installed with the old `.exe`
(NSIS) installer, the `.msi` automatically removes that installer's leftover
`C:\Program Files\Endo\bin` entry from `PATH`. Its files (directly under
`C:\Program Files\Endo\`) are not touched by the `.msi`; remove them with the old
uninstaller or by hand if you no longer need them.

### GitHub Repository

The source code, issue tracker, and development activity are hosted on GitHub:

[**github.com/contour-terminal/endo**](https://github.com/contour-terminal/endo)

### Package Managers

!!! warning "Coming Soon"
    Package manager support is on the roadmap but not yet available.

Planned package manager support includes:

| Package Manager | Platform | Status |
|----------------|----------|--------|
| Homebrew | macOS, Linux | Planned |
| Scoop | Windows | Planned |
| AUR | Arch Linux | Planned |
| APT / PPA | Debian, Ubuntu | Planned |
| RPM / COPR | Fedora, RHEL | Planned |
| Nix | NixOS, any | Planned |

If you would like to help package Endo for your preferred distribution, contributions are
welcome. See [Contributing](contributing.md) for details.

## Versioning

Endo follows [Semantic Versioning](https://semver.org/). Until the 1.0 release, the API
and language syntax may change between minor versions. After 1.0, backward compatibility
will be maintained within major versions.

### Version metadata in the binary

`endo --version` prints the full descriptive version, for example
`0.1.0-312-gfcf09f3e` — release tag `v0.1.0`, 312 commits past it, at commit
`fcf09f3e`. The same information is embedded as OS-level metadata, so tools that
never run the binary can read it too:

| Platform | Mechanism | How to read it |
|----------|-----------|----------------|
| Windows | `VS_VERSION_INFO` resource | `(Get-Command endo.exe).Version` |
| macOS | embedded `__TEXT,__info_plist` section | `otool -P $(which endo)` |
| Linux | `.note.package` ELF note ([ELF package metadata](https://systemd.io/ELF_PACKAGE_METADATA/)) | `readelf -p .note.package $(which endo)` |

The embedded numeric version has **four** fields —
`MAJOR.MINOR.PATCH.COMMITS`, so `0.1.0.312` above. The first three are the
release tag's own components; the fourth is the number of commits since that
tag, and is `0` for a release build.

This deliberately differs from the version the **packages** carry (`0.1.312` for
the same build — the MSI `ProductVersion`, the `Program Files\Endo\<version>\`
directory, the `.deb`/`.rpm` version). Windows Installer compares only three
fields, so the packaged version has to fold the commit distance into the patch
field to stay unique and increasing between releases. Binary metadata has a
fourth field available and uses it, which keeps the release's real patch number
visible. Releases built from a clean tag are unambiguous either way: `0.1.0`
and `0.1.0.0`.

Both are derived at **configure** time from `git describe`. Committing without
re-running CMake leaves the previous commit count embedded until the next
configure.

The Linux note's `type` field defaults to `cmake`; a distribution build can set
`-DENDO_PACKAGE_METADATA_TYPE=deb` (or `rpm`, …) to identify the packaging it
belongs to. The note is only emitted when the linker supports
`--package-metadata` (GNU ld 2.39+, LLVM lld 15+); configure says so when it
does not.
