---
title: Shell Configuration
description: Configure the Endo shell -- startup file, prompt, aliases, key bindings, and environment.
---

# Shell Configuration

You configure Endo with a startup file, properties of the shell, aliases and key bindings.

## Startup File

Endo runs `~/.config/endo/init.endo` when it starts. The file has the rules of every Endo file: commands
begin with `&`, types are checked, and a `uses` line names what its top-level code does.

<!-- strict: stand-in -->
<!-- endo-no-check -->
```endo
# ~/.config/endo/init.endo
uses state, env

# Prompt
Prompt.preset <- Prompt.Preset.EndoSignature
Prompt.layout <- Prompt.Layout.TwoLine

# Aliases
let ll ...args = & exa -l ...args
let gs ...args = & git status ...args
let gd ...args = & git diff ...args

# Environment
let export EDITOR = "nvim"
let export PAGER = "less"
```

`state` covers the properties of the shell, and `env` the variables of the environment. An alias runs
nothing until you call it, so it needs no word there.

Changes take effect in the next session. What the file defines can be used at the prompt.

**Mistakes.** A mistake does not keep the shell from starting. Endo prints its place and leaves out the
faulty statement and those that use names from it. All others run.

**Failures.** If a statement fails while it runs, the file stops there, as every script does. What came before it
stays, and Endo prints the line and which lines did not run. Aliases behind it can be missing too, so put them in
front of what can fail. To go on after a command that can fail, write `ignore (& cmd)`, or handle the error with
`try`.

If the file takes long, Endo says so after two seconds. Ctrl-C ends the file, not the shell. `exit` cannot be used in
it; to skip a part, put that into an `if`.

To start without the file:

```bash
endo --no-profile
```

Only the prompt runs `init.endo`. `endo -c`, scripts and input from a pipe do not, so they behave the same for
everybody.

## Directory Configurations

A folder can have a file `.local-env.endo`. Endo runs it when you enter the folder or one below it, once you have
allowed it with [`dirconfig allow`](builtins.md#dirconfig).

The first time you enter, Endo only tells you that the file is there. Read the file, and then allow it:

```
$ cd project
endo: this folder has a file with settings for the shell, '/home/me/project/.local-env.endo'; it does not run until you allow it
endo: it runs commands, and can change variables and settings of the shell; the programs that it runs are not checked
endo: read it first, then run 'dirconfig allow /home/me/project'
$ dirconfig allow
endo: '/home/me/project/.local-env.endo'
endo: it runs commands, and can change variables and settings of the shell; the programs that it runs are not checked
endo: read the file before you agree
It defines:
  EDITOR: environment variable   <- replaces your value
  ls: function   <- hides the command or function of this name
  port: i64
Trust it as it is now, and run it? [y/N]
```

The list starts with the environment variables and with what hides a command or replaces an earlier name. These are always
all there. Of the other names there are at most 40, and Endo counts the rest. The list does not tell what the file
*runs*: any command in it runs with your rights as soon as you agree.

- **Your approval is for the text that Endo has read.** It ends when the file changes, or a module that it
  imports. Then Endo tells you on entering, and nothing runs until you allow it again. Modules from your own module
  folder do not count, unless the project is in there. Programs and scripts that the file starts are not checked.
- **You stay in the folder that you entered.** If the file changes the folder, Endo goes back and says so.
- **It runs as a whole or not at all.** If it fails or you press Ctrl-C, nothing that it has set stays. Endo tells
  you the line, and `dirconfig reload` tries again.
- `dirconfig deny` keeps the file from running without telling you each time. `dirconfig revoke` forgets either
  decision.
- `dirconfig status` tells which files count in the current folder and whether they are active, and `dirconfig list`
  all your decisions.
- `dirconfig reload` runs the allowed files again.
- If a module has changed since this shell read it, `dirconfig allow` refuses. Start a new shell, and allow it there.

When you leave the folder, Endo takes back what the file has changed:

- Variables get the value from before. One that the file has added is gone, and one that it has removed is back.
- Properties of the shell, such as `Prompt.layout`, get the value from before too.
- Keys do again what they did before.
- What the file defines, such as an alias, is gone.

The same happens if the file fails while it runs.

Some things stay:

- What you have changed yourself since then. If you set `EDITOR` at the prompt after the file has set it, your
  value stays.
  The same holds for a key that you have bound or unbound.
- The working directory, with `PWD` and `OLDPWD`.

**Modules run only once.** If the file imports a module, the module's top-level code runs the first time and not
each time you enter the folder. Endo sets the variables of the module again, but not one that you have changed
since you left. So if a module puts a folder in front of `PATH`, and you change `PATH` later, the folder is missing
the next time. What must happen each time you enter belongs in `.local-env.endo` itself.

## Environment Variables

### Setting Variables

In a file:

<!-- strict -->
<!-- endo-no-check -->
```endo
uses env

let export EDITOR = "nvim"
let export PATH = $"/usr/local/bin{Path.delimiter}{env "PATH" ?| ""}"
```

At the prompt you can also write `export EDITOR=nvim`.

An exported value is a text, a truth value or a number.

### Reading Variables

`env` gives an option, since a variable can be missing. `?|` gives a value for that case.

<!-- strict -->
<!-- endo-no-check -->
```endo
uses console, env

match env "HOME" with
| Some dir -> println $"Home: {dir}"
| None -> println "HOME is not set"

let editor = env "EDITOR" ?| "vi"
println editor
```

At the prompt, `$HOME` and `${HOME}` work too, and `$?` is the exit code of the last command. The forms
`$$`, `$!`, `$0` and `$1` to `$9` do not exist.

## Properties

A property is a setting of the shell. You set it with `<-`. `init.endo`, directory configurations, files that
you `source` and the prompt can set and read properties. A completer can only read them. Scripts and modules do
not have them.

| Property | Type | What it is |
|---|---|---|
| `Prompt.preset` | `Prompt.Preset` | the look of the prompt as a whole |
| `Prompt.layout` | `Prompt.Layout` | how the parts are arranged |
| `Prompt.separator` | `Prompt.Separator` | what stands between the parts |
| `Prompt.transient` | `Prompt.Transient` | what remains of the prompt once a command runs |
| `Prompt.indicator` | `unit -> str` | the text in front of the input |
| `Prompt.spacing` | `i64` | empty lines above and below the prompt, 0 or 1 |
| `Prompt.durationThreshold` | `i64` | from how many milliseconds on the duration of a command is shown |
| `Prompt.colorBackground` | `str` | the color behind the prompt |
| `Prompt.color…` | `unit -> str` | 14 other colors, see [Colors](#colors) |
| `Shell.exitConfirmTimeout` | `i64` | milliseconds for the second Ctrl+D |
| `Shell.lsIcons` | `bool` | icons in the output of `ls` |
| `Shell.lsDirectorySlash` | `bool` | a slash behind directories in the output of `ls` |
| `Shell.hyperlinks` | `bool` | paths that can be clicked |
| `Shell.integration` | `bool` | messages to the terminal about prompts and commands |
| `Shell.isInteractive` | `bool` | whether a user types the commands; read-only |

A wrong value is an error before the file runs. The cases of a type stand behind its name, as in
`Prompt.Layout.TwoLine`.

### Presets

<!-- strict: stand-in -->
<!-- endo-no-check -->
```endo
Prompt.preset <- Prompt.Preset.MinimalArrow
```

The presets are `MinimalArrow`, `LambdaClean`, `OpencodeBar`, `Powerline`, `Transient`, `Dashboard`,
`BoxedModule`, `GradientGlow`, `ContextAdaptive` and `EndoSignature`. The default is `EndoSignature`. It has a
transparent background; set `Prompt.colorBackground` to change that.

**Set the preset first.** It sets all other `Prompt` properties, the colors too, and
`Shell.exitConfirmTimeout`.

Most presets begin the prompt with `user@host`, for example `alice@web-prod-01`. The user is taken from `USER`,
`LOGNAME` or, on Windows, `USERNAME`. `MinimalArrow` and `LambdaClean` leave this out.

### Layout

<!-- strict: stand-in -->
<!-- endo-no-check -->
```endo
# Everything on one line
Prompt.layout <- Prompt.Layout.SingleLine

# Information above, the input below
Prompt.layout <- Prompt.Layout.TwoLine

# In a frame
Prompt.layout <- Prompt.Layout.Boxed

# Segments with arrows between them
Prompt.layout <- Prompt.Layout.Powerline
```

### Separator

<!-- strict: stand-in -->
<!-- endo-no-check -->
```endo
Prompt.separator <- Prompt.Separator.Bar
```

The cases are `Hidden`, `Bar`, `Powerline`, `Rounded` and `Boxed`.

### Indicator

The indicator is a function that gives the text in front of the input. Write the blank at its end yourself.

<!-- strict: stand-in -->
<!-- endo-no-check -->
```endo
Prompt.indicator <- fun () -> "> "
```

It can depend on the state of the shell:

<!-- strict: stand-in -->
<!-- endo-no-check -->
```endo
uses state

let folder () = $"{env "PWD" ?| ""} => "
Prompt.indicator <- folder
```

The shell calls the function again when the working directory, the exit code or the duration of the last command
has changed, not for each key. It waits for the function, so a slow one delays the prompt. If the function
fails or gives an empty text, the indicator of the preset is shown.

### Transient Prompt

Once a command runs, the prompt above it can shrink, so that the scrollback stays short.

<!-- strict: stand-in -->
<!-- endo-no-check -->
```endo
# Only the indicator remains
Prompt.transient <- Prompt.Transient.Minimal

# An arrow remains
Prompt.transient <- Prompt.Transient.Arrow

# The whole prompt remains
Prompt.transient <- Prompt.Transient.Off
```

### Spacing

<!-- strict: stand-in -->
<!-- endo-no-check -->
```endo
# No empty lines around the prompt; the default is 1
Prompt.spacing <- 0
```

### Duration of Commands

<!-- strict: stand-in -->
<!-- endo-no-check -->
```endo
# Show the duration from 5 seconds on; the default is 2000
Prompt.durationThreshold <- 5000
```

### Colors

A color is a text:

- `"#FF6600"` is one color.
- `"#5078FF:#00DCC8"` is a gradient, with two or more colors.
- `"theme"` is the color of the preset.
- `"transparent"` is the background of the terminal. Only `Prompt.colorBackground` has it.

`Prompt.colorBackground` is a plain value and has no gradients. All other colors are functions, so that they can
depend on something.

<!-- strict: stand-in -->
<!-- endo-no-check -->
```endo
Prompt.colorBackground <- "transparent"
Prompt.colorPath <- fun () -> "#5078FF:#00DCC8"
Prompt.colorIndicator <- fun () -> "#50FA7B"
```

A text that is no color has no effect for the background. For the others it means the color of the preset.

| Property | Color of |
|---|---|
| `Prompt.colorBackground` | the background |
| `Prompt.colorPath` | the working directory |
| `Prompt.colorGitClean` | the git branch without changes |
| `Prompt.colorGitDirty` | the git branch with changes |
| `Prompt.colorGitStaged` | the git branch with staged changes |
| `Prompt.colorIndicator` | the indicator |
| `Prompt.colorIndicatorError` | the indicator after a command that failed |
| `Prompt.colorExitCode` | the exit code |
| `Prompt.colorDuration` | the duration of the last command |
| `Prompt.colorHostname` | the host in `user@host` |
| `Prompt.colorUsername` | the user in `user@host` |
| `Prompt.colorSeparator` | the bar or separator |
| `Prompt.colorBadge` | the background of a badge |
| `Prompt.colorBadgeText` | the text of a badge |
| `Prompt.colorClock` | the time of day |

A complete example:

<!-- strict: stand-in -->
<!-- endo-no-check -->
```endo
uses state

Prompt.preset <- Prompt.Preset.OpencodeBar

Prompt.colorBackground <- "#1A1B26"
Prompt.colorPath <- fun () -> "#7AA2F7:#BB9AF7"
Prompt.colorGitClean <- fun () -> "#9ECE6A"
Prompt.colorGitDirty <- fun () -> "#F7768E"
Prompt.colorSeparator <- fun () -> "#565F89"
Prompt.colorIndicator <- fun () -> "#7DCFFF"
Prompt.colorIndicatorError <- fun () -> "#F7768E"
```

### Leaving the Shell

The first Ctrl+D shows a hint. A second one within the timeout ends the shell.

<!-- strict: stand-in -->
<!-- endo-no-check -->
```endo
# Two seconds; the default is 1000
Shell.exitConfirmTimeout <- 2000

# End at the first Ctrl+D
Shell.exitConfirmTimeout <- 0
```

### Output of `ls`

<!-- strict: stand-in -->
<!-- endo-no-check -->
```endo
Shell.lsIcons <- false
Shell.lsDirectorySlash <- false
```

Both are on by default. The icons need a [Nerd Font](https://www.nerdfonts.com/).

### Paths That Can Be Clicked

<!-- strict: stand-in -->
<!-- endo-no-check -->
```endo
Shell.hyperlinks <- false
```

This is on by default. Endo then writes
[OSC 8](https://gist.github.com/egmontkob/eb114294efbcd5adb1944c9f3cb5feda) links for the working directory in the
prompt, the names in the output of `ls` and `find`, and `filename:line` in that of `grep`. Links go only to a
terminal, never into a pipe or file. `grep --color=never` leaves them out too. Whether a click opens the file,
and at the right line, depends on the terminal. Turn this off if your terminal or multiplexer shows the
sequences as text.

### Terminal Integration

<!-- strict: stand-in -->
<!-- endo-no-check -->
```endo
Shell.integration <- false
```

This is on by default. Endo tells the terminal where prompts and commands begin and end, which directory is current,
and a few variables. It does not affect the window title, links or the `set-user-var` command. See
[Shell Integration](shell-integration.md).

### Reading Properties

<!-- strict: stand-in -->
<!-- endo-no-check -->
```endo
uses console, state

if Prompt.spacing == 0 then println "compact"

if Shell.isInteractive then
    Prompt.layout <- Prompt.Layout.TwoLine

match Prompt.transient with
| Prompt.Transient.Off -> println "the prompt stays"
| Prompt.Transient.Minimal | Prompt.Transient.Arrow -> println "the prompt shrinks"
```

`Shell.isInteractive` is false for `endo -c`. It can only be read. The properties that are functions, which are the
indicator and all colors but the background, can only be set.

## Aliases

An alias is a function that passes on its arguments:

<!-- strict: commands -->
<!-- endo-no-check -->
```endo
let ll ...args = & exa --long --group --header ...args
let la ...args = & exa -la ...args
let gs ...args = & git status ...args
let gco ...args = & git checkout ...args
```

At the prompt:

<!-- strict: unchecked -->
<!-- endo-no-check -->
```endo
ll                      # exa --long --group --header
ll /tmp                 # exa --long --group --header /tmp
gs -s                   # git status -s
```

An alias wins over a program of the same name. In its own definition, `&` always means the program or built-in
command, so `let ls ...args = & ls -l ...args` does not call itself. An alias cannot be a stage of a pipeline.

Without `...args`, `let ls = & ls -l` is no alias: it runs `ls` once, and `ls` is then how that ended. Endo warns if the
name is that of the command.

## Key Bindings

At the prompt, `bind` shows and changes the key bindings:

<!-- strict: unchecked -->
<!-- endo-no-check -->
```endo
bind                    # list all
bind ctrl+y yank        # bind a key to an action
bind -r ctrl+y          # remove a binding
bind --reset            # back to the defaults
bind --help             # actions and names of keys
```

In `init.endo` and in a directory config, use the functions. They give a `result`, so a `?` stands behind them:

<!-- strict: stand-in -->
<!-- endo-no-check -->
```endo
uses state

(Shell.bind "ctrl+y" "yank")?   // bind a key to an action
(Shell.unbind "ctrl+z")?        // remove a binding
(Shell.resetBindings ())?       // back to the defaults
```

What a [directory config](#directory-configurations) has bound or removed is given back when you leave the folder.

### Key Format

Keys are specified as modifier+key combinations:

- `ctrl+a`, `ctrl+shift+a`
- `alt+f`, `alt+b`
- `shift+left`, `shift+right`
- `home`, `end`, `delete`
- `f1` through `f12`

### Default Bindings

#### Undo / Redo

| Key | Action |
|-----|--------|
| `ctrl+z` | Undo |
| `ctrl+y` | Redo |
| `ctrl+shift+z` | Redo |

#### Clipboard & Selection

| Key | Action |
|-----|--------|
| `ctrl+c` | Copy (or interrupt if no selection) |
| `ctrl+x` | Cut |
| `ctrl+shift+a` | Select all |

!!! tip
    Paste has no default binding. Terminal paste is handled natively via the terminal's
    paste event (`ctrl+v` or `ctrl+shift+v` depending on terminal). To bind the kill ring
    paste action, run: `bind ctrl+v paste`

#### Movement

| Key | Action |
|-----|--------|
| `ctrl+a` | Smart move to line start (toggles between first non-space and column 0) |
| `ctrl+e` | Smart move to line end |
| `ctrl+f` | Move forward one character |
| `ctrl+b` | Move backward one character |
| `alt+f` | Move forward one word |
| `alt+b` | Move backward one word |
| `ctrl+p` | Move up one line |
| `ctrl+n` | Move down one line |
| `left` | Move backward one character |
| `right` | Move forward one character |
| `ctrl+left` | Move backward one word |
| `ctrl+right` | Move forward one word |
| `up` | Move up / history previous |
| `down` | Move down / history next |
| `home` | Move to line start |
| `end` | Move to line end |
| `ctrl+home` | Move to buffer start |
| `ctrl+end` | Move to buffer end |

#### Editing

| Key | Action |
|-----|--------|
| `backspace` | Delete character backward |
| `delete` | Delete character forward |
| `ctrl+d` | Delete character forward (EOF on empty line) |
| `ctrl+backspace` | Delete word backward (stops at `/`, `.`, `-` boundaries) |
| `alt+backspace` | Delete whole whitespace-delimited word backward |
| `ctrl+w` | Delete word backward (stops at `/`, `.`, `-` boundaries) |
| `alt+d` | Delete word forward |
| `ctrl+k` | Kill to end of line |
| `ctrl+u` | Kill to start of line |

!!! tip
    Transpose has no default binding. To bind it, run: `bind ctrl+t transpose`

#### Kill Ring

| Key | Action |
|-----|--------|
| `alt+y` | Yank pop (cycle through kill ring) |

!!! tip
    Yank has no default binding (it was `ctrl+y` which is now Redo). To restore the
    Emacs-style binding, run: `bind ctrl+y yank`

#### Control

| Key | Action |
|-----|--------|
| `enter` | Submit command |
| `shift+enter` | Insert newline (multiline editing) |
| `alt+enter` | Insert newline (multiline editing) |
| `tab` | Trigger completion |
| `ctrl+space` | Trigger completion (always shows popup) |
| `ctrl+l` | Clear screen |
| `ctrl+r` | History search |
| `right` / `end` / `ctrl+e` | Accept ghost text suggestion (when at end of line) |

### Action Reference

All bindable action names for use with `bind`:

| Category | Actions |
|----------|---------|
| Movement | `move-forward-char`, `move-backward-char`, `move-forward-word`, `move-backward-word`, `move-to-line-start`, `move-to-line-end`, `move-to-buffer-start`, `move-to-buffer-end`, `move-up`, `move-down`, `smart-move-to-line-start`, `smart-move-to-line-end` |
| Editing | `delete-char-backward`, `delete-char-forward`, `delete-word`, `delete-word-backward`, `delete-big-word-backward`, `kill-to-end`, `kill-to-start`, `transpose` |
| Undo / Redo | `undo`, `redo` |
| Kill Ring | `yank`, `yank-pop` |
| Selection | `select-all` |
| Clipboard | `cut`, `copy`, `paste` |
| Control | `submit`, `abort`, `insert-newline` |
| History | `history-prev`, `history-next` |
