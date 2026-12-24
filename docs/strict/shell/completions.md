---
title: Completions
description: How endo's tab-completion system works, and how to write custom completers.
---

# Completions

Endo ships with a rich, context-aware completion system that activates on **Tab** or
**Ctrl+Space**. Built-in providers handle commands, file paths, variables, F# dot-access,
and history suggestions. On top of that, scripted completers -- written in endo itself --
add command-specific completions for tools like `git`, `ssh`, `cmake`, and more.

## Built-in Completion Types

### Command Completion

When the cursor is at the first token position, endo completes builtins and executables
found on `$PATH`. Results are ranked by a combination of prefix match quality and
history-based recency -- commands you run often appear first.

```
$ gi<Tab>
  git   gist   gimp   ...
```

### Program Name Completion

Some arguments name a *program* rather than a file. `which` is the clearest case: its
arguments are looked up in `$PATH`, so completing them against the current directory would
offer names it cannot resolve. There, endo completes `$PATH` executables instead, annotated
with the path each one resolves to:

```
$ which gi<Tab>
  git       /usr/bin/git
  git-lfs   /usr/bin/git-lfs
  gio       /usr/bin/gio
```

File-path suggestions are suppressed while the prefix looks like a program name. Because
`which` also accepts a path argument, a path-shaped prefix (`./`, `/`, `~`) switches back to
file completion.

The same applies to commands whose arguments name a running process -- `pgrep`, `pidof` and
`pkill` complete against live process names.

### File Path Completion

Anywhere an argument is expected, endo completes file and directory paths. Tilde expansion
(`~`, `~user`) works transparently.

```
$ cat ~/Doc<Tab>
  ~/Documents/
```

Directories are shown with a trailing `/` to distinguish them from files.

#### Automatic quoting

When a completed path contains characters that would otherwise split it into several
tokens — a space, `!`, `$`, a leading `//` (UNC), and so on — endo inserts it **wrapped in
double quotes** so it stays a single argument (or program name):

```
$ cat X:/Program<Tab>
  cat "X:/Program Files/
```

A directory completion leaves the quote open so the next **Tab** continues inside it; a
file (final) completion closes the quote. If you are already inside an open quote when you
press **Tab**, endo escapes the inserted text for that quote instead of opening a new one.
This is the same quoting you would write by hand to run a program at such a path, e.g.
`& "X:/Program Files/tool.exe"` (see
[Command Execution → Quoting the Program Path](../language/command-execution.md#quoting-the-program-path)).
In a file, write the `&` in front; at the prompt it may be left out.

### Variable Completion

After `$` or `${`, also in double quotes, and behind `export` and `unset`, Endo completes the names of
environment variables, those of `let export` included. The value is shown beside the name, unless it may be a
secret, as for a name with `KEY`, `TOKEN` or `PASS` in it.

```
$ echo $HO<Tab>
  HOME   HOMEBREW_PREFIX
```

### F# Dot-Access Completion

Inside F# expressions, typing a dot after a module name, a variable, or the underscore
placeholder triggers member completion:

- **Module access** -- `Option.` completes to `map`, `bind`, `defaultValue`, etc.
- **Record field access** -- `_.pid`, `_.user` when the pipeline carries a record type.
- **Value method access** -- `myVar.` shows methods applicable to the bound value's type.

```
[Some 1; None; Some 3] |> filter (Option.▏)
```

### Let Binding Completion

`let` bindings and function definitions from earlier lines are offered as completions in
expression position. This covers both values and user-defined functions.

### History Ghost Text

Endo provides fish-style inline suggestions drawn from command history. As you type, the
best matching previous command appears as dimmed "ghost text" to the right of your cursor.
Press **Right**, **End**, or **Ctrl+E** to accept the suggestion.

## Writing Custom Completers

Custom completers are `.endo` scripts that teach endo how to complete arguments for a
specific external command. They use the `Completion` module to construct structured
completion entries and register a completer function.

### The Completion Module

The `Completion` module provides functions for building and registering completers.

#### `Completion.register`

```
Completion.register "command" function_name
```

Registers `function_name` as the completer for `command`. When the user presses Tab after
typing `command`, endo invokes `function_name` with the current arguments and prefix. The command
name comes from this call, not from the file name. The script that registers declares `state` and
the effects of the function in its `uses` line.

The older `register_completer` is gone; `Completion.register` takes its place. The function may
also be written where it is registered:

```endo
uses state

Completion.register "greet" (fun args prefix ->
    match args with
    | [] -> [
        Completion.entry "hello";
        Completion.described "--shout" "In upper case";
        Completion.detailed "--help" "Show help" "Prints the **options** of greet."
      ]
    | _ -> [])
```

#### `Completion.entry`

```
Completion.entry "text"
```

Creates a plain completion entry with no description.

#### `Completion.described`

```
Completion.described "text" "description"
```

Creates a completion entry with a short description that appears right-aligned in the
completion menu.

#### `Completion.detailed`

```
Completion.detailed "text" "description" "markdown detail"
```

Creates a completion entry with both a short description (shown in the menu) and a longer
markdown string displayed in the **detail panel** when the entry is selected.

#### `Completion.text`

```
Completion.text entry
```

Extracts the text string from a `Completion` value. Useful when you need to inspect
or transform entries after construction.

### Completer Function Signature

A completer function receives two arguments:

```
let my_complete (args: list<str>) (prefix: str) =
    ...
```

| Parameter | Type | Description |
|-----------|------|-------------|
| `args`    | `list<str>` | Tokens after the command name, excluding the word currently being typed. |
| `prefix`  | `str` | The word being typed (may be empty when the user presses Tab after a space). |

The function returns a `list<Completion>`. A list has one element type, so a plain string is
written as `Completion.entry "text"`.

!!! tip
    The `prefix` is used by endo's fuzzy matcher to filter and rank results. You do not
    need to filter by prefix yourself -- just return all candidates for the current
    argument position and let endo handle the matching.

### Full Example

Here is a completer for a hypothetical `deploy` tool that has subcommands, options, and
dynamic environment names:

```endo
uses process, state

let environments () =
    let output =
        try (& deploy env list --quiet | (lines)) with
        | Error _ -> []
    output |> filter (_ != "") |> map Completion.entry

let deploy_complete (args: list<str>) (prefix: str) =
    let subcommands = [
        Completion.described "push" "Deploy to environment";
        Completion.described "rollback" "Revert last deployment";
        Completion.described "status" "Show deployment status";
        Completion.described "logs" "View deployment logs"
    ]
    let global_options = [
        Completion.described "--env" "Target environment";
        Completion.described "--dry-run" "Preview without deploying";
        Completion.described "--verbose" "Show detailed output";
        Completion.described "--config" "Config file path"
    ]
    match args with
    | [] when startsWith "-" prefix -> global_options
    | [] -> subcommands
    | ["push"; "--env"] -> environments ()
    | ["rollback"; "--env"] -> environments ()
    | ["push"] when startsWith "-" prefix -> global_options
    | ["rollback"] when startsWith "-" prefix -> global_options
    | _ when startsWith "-" prefix -> global_options
    | _ -> []

Completion.register "deploy" deploy_complete
```

Key patterns used here:

- **`match args with`** dispatches on the tokens already typed, determining what to
  complete next (subcommand, option, or dynamic value).
- **`when startsWith "-" prefix`** guards detect when the user is typing an option flag.
- **`(& command)`** fetches dynamic values at completion time. It gives a `result`, so the
  completer says what to offer if the command fails.
- **`Completion.described`** provides short help text for each entry.
- **Returning `[]`** signals that no completions are available, which falls back to file
  path completion.

### Shared Modules

Completers share code through modules. A file with a PascalCase name in a completer folder is a
module; every other file is a completer. For example, the bundled module `SshHosts.endo` reads
the hosts from `~/.ssh/config`:

```endo
/// @return The first name on a `Host` line, or an empty string if there is none.
let private host_name (line: str): str =
    match split " " line with
    | _ :: host :: _ -> host
    | _ -> ""

/// @return The names of all hosts, without patterns such as `*.example.com`. Empty if there is no
///         configuration that can be read.
let ssh_hosts (): list<str>
    uses fs.read, env
  =
    match env "HOME" with
    | None -> []
    | Some home ->
        match File.readAll $"{home}/.ssh/config" with
        | Error _ -> []
        | Ok config ->
            config
                |> lines
                |> filter (fun line -> startsWith "host " (toLower line))
                |> map host_name
                |> filter (_ != "")
                |> filter (fun host -> not (contains "*" host))
```

The `ssh`, `scp`, and `ssh-copy-id` completers start with `import SshHosts` and call
`SshHosts.ssh_hosts ()` to offer host completions. A completer sees only its own definitions, its
imports and the standard library.

### Where to Put Completers

Completer scripts are in two directories:

| Location | Purpose |
|----------|---------|
| `~/.config/endo/completers/` | **User completers** -- they come before the bundled ones. |
| `share/endo/strict/completers/` (relative to the endo installation) | **Bundled completers** -- shipped with endo. |

If a file with the same name exists in both directories, the user version takes precedence
and the bundled version is skipped. A completer with a mistake does not run at all.

Completers run when you first complete the arguments of a command that needs them. If one of
yours is named like the command, such as `git.endo` for `git`, only that one runs. Otherwise all
of yours run, in alphabetical order, since each can be for any command. A bundled completer runs
only for the command of its name, and only if nothing else completes it. So name a file like its
command: then the first **Tab** is fast.

!!! tip
    To override a bundled completer, create a file with the same name in
    `~/.config/endo/completers/`. To disable a bundled completer entirely, create an empty
    file with the same name.

## The Completion Popup

When completions are available, endo displays a popup menu below the cursor.

### Menu Layout

Each row in the menu shows:

- **Completion text** on the left, with fuzzy-matched characters highlighted.
- **Description** right-aligned in a dimmer color (if the entry has one).

### Detail Panel

When the selected entry has a markdown `detail` string (created via `Completion.detailed`),
a side panel appears next to the menu displaying the rendered markdown content. This is
useful for showing man-page excerpts, usage examples, or extended documentation.

### Keyboard Navigation

| Key | Action |
|-----|--------|
| Tab / Down | Select next item |
| Up | Select previous item |
| Enter | Accept selected completion |
| Escape | Dismiss popup |
| Page Down | Jump down one page |
| Page Up | Jump up one page |

As you continue typing, the menu filters in real-time using fuzzy matching. Items that no
longer match are removed and scores are recalculated.

## Bundled Completers

Endo ships with completers for the following commands:

| Command | Script | Highlights |
|---------|--------|------------|
| `ssh` | `ssh.endo` | Options with descriptions, host completion from `~/.ssh/config` |
| `scp` | `scp.endo` | Options with descriptions, host completion |
| `ssh-copy-id` | `ssh-copy-id.endo` | Options, hosts, file-path option detection |
| `cmake` | `cmake.endo` | Options, `--preset` from project, generators, build configs |
| `ctest` | `ctest.endo` | Options, `--preset` from project, build configs |
| `gh` | `gh.endo` | Full subcommand tree for GitHub CLI |
| `glab` | `glab.endo` | Full subcommand tree for GitLab CLI, with alias resolution |
| `flatpak` | `flatpak.endo` | Subcommands, dynamic app/remote listing |
| `claude` | `claude.endo` | Subcommands, model names, permission modes, output formats |

These serve as good reference implementations when writing your own completers.
