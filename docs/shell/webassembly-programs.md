---
title: WebAssembly Programs
description: How Endo runs WebAssembly files as commands, and what such a program may do.
---

# WebAssembly Programs

A WebAssembly file is a command like any other program. Endo contains a WebAssembly runtime,
[Isoline](https://github.com/contour-terminal/isoline), and runs the file with it:

```endo-prompt
./tool.wasm --verbose notes.txt
echo hello | ./tool.wasm | sort > out.txt
```

The same works in files (`& ./tool.wasm x`), with `exec` and with `timeout`.

## Which Files

- A file is recognized by its first bytes (`\0asm`), whatever its name is.
- On Linux and macOS it has to be executable, like every program: `chmod +x tool.wasm`. Windows has no such permission.
- A file in a folder of `PATH` is found by its whole name, as in `tool.wasm`. `which`, completion and the colors of
  the prompt know it as a command.

These can run:

| File | Runs |
|---|---|
| A component for WASI 0.3 (`wasi:cli/run@0.3`) | yes |
| A module that imports nothing and exports `_start` | yes, but it can neither read nor print, and takes no arguments |
| A program for WASI 0.1 (`wasip1`) or WASI 0.2 (`wasip2`) | no; the message says for which version it was made |
| A component without `wasi:cli/run`, such as a web service | no |

Most compilers still make programs for WASI 0.1 or 0.2 unless told otherwise.

## What a Program May Do

A WebAssembly program does not get the rights of the user. Without anything further it has only:

- its arguments, of which the first is the name of the file without its folder,
- standard input, output and error, with their pipes and redirects,
- the time and random numbers,
- the variables that stand in front of the command, as in `& { LANG = "en" } ./tool.wasm`.

It sees **no files, no other environment variables and no network**, not even the current folder. If a program
fails after it has asked for a folder or the network without having been given any, Endo says so, and how to change it:

```
endo: './tool.wasm' may not use any folder; to allow it, run: endo wasm run --dir . ./tool.wasm
```

### Allowing More

`endo wasm run` runs a file with more rights. Its options stand in front of the file; everything behind the file belongs
to the program:

```endo-prompt
endo wasm run --dir . ./tool.wasm notes.txt
endo wasm run --read-only-dir /usr/share/dict::/words --env HOME ./tool.wasm
```

| Option | Allows |
|---|---|
| `--dir HOST[::GUEST]` | to read and change the folder `HOST`, which the program sees as `GUEST`, or by the same name |
| `--read-only-dir HOST[::GUEST]` | to read that folder |
| `--env NAME[=VALUE]` | to see the variable, with this value or the one it has |
| `--cwd GUEST` | nothing; tells the program its working directory |
| `--allow-lookup NAME` | to look up the address of a host; `*.example.com` and `*` stand for several |
| `--allow-connect ADDRESS:PORT` | to connect to it; `*` stands for any address or port |
| `--allow-bind ADDRESS:PORT`, `--allow-listen ADDRESS:PORT` | to bind a socket to it, and to accept connections there |
| `--inherit-network` | to use the whole network |

All but `--cwd` and `--inherit-network` can be given several times. `endo wasm --help` lists them, too. Nothing else
grants rights: there is no variable or file that does it for all programs.

A folder that contains Isoline's key (`~/.config/isoline`), such as the home directory itself, cannot be allowed.

To always run a program with the same rights, define a function in `init.endo`:

<!-- endo-no-check -->
```endo
let tool ...words = & endo wasm run --dir . /home/me/bin/tool.wasm ...words
```

## How It Runs

Each program runs in a process of its own: Endo starts itself as `endo wasm run -- FILE …`. So jobs (`&`, `fg`,
Ctrl+Z), Ctrl+C, signals and `timeout` work as for every other program. In the list of processes it is called
`endo`.

The exit code is the one of the program. Others are:

| Code | Meaning |
|---|---|
| 125 | wrong options, a folder that cannot be allowed, or a failure of the runtime |
| 126 | the file cannot be run |
| 127 | there is no such file |
| 130 | ended by Ctrl+C |
| 134 | the program ran into a trap, such as a division by zero |

## Limits

- The program is compiled at each start, which takes a while for a large one. The compiled code is not kept.
- `https` does not work, since Endo's Isoline is built without TLS.
- If the next command of a pipeline ends early, as in `./tool.wasm | head -n 1`, the program is not ended by that. Its
  writes fail, and it decides itself what to do.
- Isoline creates its key file in `~/.config/isoline` (`%LOCALAPPDATA%\isoline\key` on Windows) when a component runs for
  the first time, although Endo does not need it. Without a home directory that can be written to, components do not run.
