---
title: Language Server
description: What the language server of Endo offers to editors, and what it does not know.
---

# Language Server

`endo --lsp` is a server for the
[Language Server Protocol](https://microsoft.github.io/language-server-protocol/). It talks to the editor over its
standard input and output. The extension for Visual Studio Code in `editors/vscode` starts it by itself. Other editors
need the command `endo --lsp` for files that end with `.endo`.

It uses the same front end as `endo check` and the prompt, so all three say the same about a file.

## What it offers

| In the editor | What it does |
|---|---|
| Diagnostics | The errors and warnings of `endo check`, while you type |
| Quick fixes | The corrections that `endo check --fix` writes, one for each diagnostic |
| Hover | Type, effects and the `///` comment of a name; what a word or sign of the language means |
| Completion | Names, fields, cases, modules and words that fit at the place |
| Signature help | The parameters of the function whose call you write |
| Definition, type definition | Also in other files |
| References, highlights | All uses of a name; the highlights tell reading from writing |
| Rename | In all files of the folder, see below |
| Outline, workspace symbols | What a file defines, and a search over all files of the folder |
| Call hierarchy | Who uses a function, and which ones it uses |
| Code lenses | How often a function is used |
| Links | From `import` and `open` to the file of the module |
| Semantic colours | What each name is, also in the holes of a string |
| Inlay hints | Types that are not written: of values, parameters, loop variables and results |
| Folding, selection | Definitions, branches, comments and imports; from a name outwards to its statement |
| Formatting | As `endo format`: the whole file, some lines, or the indentation while you type |

## Files that are not open

References, rename, workspace symbols, the call hierarchy and the code lenses look at every `.endo` file below the
folders that the editor has open. Folders whose names start with a dot, `node_modules` and links to folders are left
out. If no folder is open, the files beside the open one count.

The search ends after 20,000 folders or 5,000 files. References can then be missing, and a name that other files can
use cannot be renamed.

A file that another program has changed is read again when the editor says so, or when a document is saved.

## Rename

A rename changes the definition and all uses. Before the editor gets the changes, the server reads all these files
again with the new name. If anything means something else then, nothing is changed, and the editor shows why. So a
rename cannot hide another name, or be hidden by one.

It is refused for:

- what is built in, and the names that only conditions have, such as `self`
- a module that is a file, since the file would have to be renamed
- `let export`, since programs outside of Endo know the variable by its name
- a name of a module, if the folder with that module is not open: other files could use it
- a name that also stands where the server does not know its meaning, behind a mistake or as a field in a condition

A bare name in braces is written in full: when the variable `x` becomes `n`, `{ x; y }` becomes `{ x = n; y }`.

## Limits

- Fields in conditions (`requires`, `ensures`, `where`) have no type yet, so references do not find them.
- To format some lines formats every statement of the top level that has a part in them. A `module … =` is one such
  statement.
- `.endo-format` is not read. The server formats with the defaults.
- Strings with the names of files are no links.
- The editor sends the whole text at each change.
