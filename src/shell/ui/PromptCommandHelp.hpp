// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string_view>

namespace endo
{

/// What `bind --help` says, as markdown.
inline constexpr auto PromptBindHelp = std::string_view { R"(# bind

Manage key bindings for the line editor.

## Usage

`bind [OPTIONS] [KEY ACTION]`

## Options

| Option | Description |
|--------|-------------|
| `-l`, `--list` | List all keybindings |
| `-r`, `--remove` | Remove a keybinding: `bind -r ctrl+y` |
| `--reset` | Reset all keybindings to defaults |
| `-h`, `--help` | Show this help message |

## Examples

```
bind                     # List all bindings
bind ctrl+y redo         # Bind Ctrl+Y to redo
bind ctrl+y yank         # Bind Ctrl+Y to yank (Emacs-style)
bind -r ctrl+y           # Remove Ctrl+Y binding
bind --reset             # Reset to defaults
```

## Key Format

`[modifier+]...key`

**Modifiers:** `ctrl`, `alt`, `shift`, `super`

**Keys:** `a`-`z`, `enter`, `backspace`, `delete`, `tab`, `escape`,
`up`, `down`, `left`, `right`, `home`, `end`, `f1`-`f12`

## Actions

| Category | Actions |
|----------|----------|
| Movement | `move-forward-char`, `move-backward-char`, `move-forward-word`, `move-backward-word`, `move-to-line-start`, `move-to-line-end`, `move-to-buffer-start`, `move-to-buffer-end`, `move-up`, `move-down`, `smart-move-to-line-start`, `smart-move-to-line-end` |
| Editing | `delete-char-backward`, `delete-char-forward`, `delete-word`, `delete-word-backward`, `delete-big-word-backward`, `kill-to-end`, `kill-to-start`, `transpose`, `clear-buffer` |
| Undo | `undo`, `redo` |
| Kill Ring | `yank`, `yank-pop` |
| Selection | `select-all` |
| Clipboard | `cut`, `copy`, `paste` |
| Control | `submit`, `abort`, `insert-newline`, `agent-mode`, `cycle-agent-mode`, `cycle-thinking-mode`, `cycle-model` |
| History | `history-prev`, `history-next` |
| Command Palette | `command-palette` |
)" };

/// What `history --help` says, as markdown.
inline constexpr auto PromptHistoryHelp = std::string_view { R"(# history

Display or manage command history.

## Usage

`history [N | search PATTERN | clear]`

## Subcommands

| Subcommand | Description |
|------------|-------------|
| *(none)* | List all history entries, numbered |
| `N` | List the last N entries |
| `search [--cwd] [--no-validate] PATTERN` | Search entries; `--cwd` restricts to the current directory or its ancestors, `--no-validate` skips the required-paths existence filter |
| `clear` | Clear all history |
| `-h`, `--help` | Display this help |
)" };

} // namespace endo
