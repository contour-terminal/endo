---
title: Structured Output
description: Which commands give typed records, and what is missing for a while.
---

# Structured Output

!!! note "Missing for a while"
    Endo does not parse the output of external commands into records for now. `docker ps`,
    `git log` and the like print plain text, also in front of `|>`. Output definition files
    (`*.endo-output.yml`), your own ones included, have no effect. They may come back later.

## Text from a command

In front of `|>`, a command gives its output as a `str`. Work on its lines:

```endo-prompt
docker ps | (lines) |> filter (contains "Up")
```

The same in a file:

```endo
uses process, console

(& docker ps | (lines))? |> filter (contains "Up") |> each println
```

For a command that can print JSON, `Json.query` reads values from it:

```endo
uses process, console

let json = (& docker ps --format json)?

let names = json |> lines |> map (Json.query ".Names")
println names
```

## Built-in Structured Commands

`ls` and `ps` are functions that return typed records:

| Function | Record Type | Fields |
|----------|------------|--------|
| `ps` | `ProcessInfo` | `pid`, `ppid`, `user`, `cpu`, `mem`, `command` |
| `ls` | `FileInfo` | `name`, `size`, `mode`, `mtime`, `isDir`, `isSymlink`, `target`, `path` |

At the prompt, they work directly in front of `|>`:

```endo-prompt
# Filter processes by CPU usage
ps |> filter (_.cpu > 5.0) |> sortBy _.cpu

# Find large files
ls |> filter (_.size > 1MB) |> sortBy _.size |> map _.name
```

In a file, `ps` is called with `()`, and `ls` takes a path and returns a `result`:

```endo
uses console, env, fs.read

ps () |> filter (_.cpu > 5.0) |> sortBy _.cpu |> each println

(ls ".")? |> filter (_.size > 1MB) |> sortBy _.size |> map _.name |> println
```

`jobs` lists the background jobs at the prompt as text. It has no records for now.
