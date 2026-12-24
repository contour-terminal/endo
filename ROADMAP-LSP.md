# Endo LSP Server — Implementation Status & Roadmap

This document tracks which parts of the Language Server Protocol (3.17) `endo --lsp` has.
[docs/language-server.md](docs/language-server.md) describes it for users.

Since version 0.3.0, the server is a new one, on the front end (`src/frontend`). What it knows about a source is in
`src/ide`, without any protocol; `src/lsp` puts that into JSON-RPC 2.0 over stdio.

**Legend:** [x] Implemented | [~] Partial | [ ] Not yet implemented

---

## Documents

- [x] `initialize`, `initialized`, `shutdown`, `exit`, and errors for what comes at the wrong time
- [x] `didOpen`, `didChange`, `didSave`, `didClose`, `didChangeWatchedFiles`
- [~] The whole text is sent at each change (`TextDocumentSyncKind=1`), not only what is new
- [x] `publishDiagnostics`, also for the open files that import a changed one

## What stands at a place

- [x] `hover`: type, effects, comment; what is not declared, and what is not known
- [x] `completion` with `completionItem/resolve`
- [x] `signatureHelp`: also for cases and for `value.function`
- [x] `definition`, `typeDefinition`: also in other files
- [x] `references`, `documentHighlight` with reading and writing
- [x] `prepareRename`, `rename`: also in other files; refused if anything would mean something else
- [x] `prepareCallHierarchy`, `callHierarchy/incomingCalls`, `callHierarchy/outgoingCalls`
- [ ] The effects of a parameter that takes any function, and of local functions that call one
- [ ] Fields in conditions: they have no type yet, so references do not find them, and a rename is refused

## A whole file

- [x] `documentSymbol`: definitions with their fields, cases and named inner functions
- [x] `workspace/symbol`: all files of the folder
- [x] `semanticTokens/full`, `/full/delta` and `/range`
- [x] `inlayHint`: types that are not written
- [ ] Inlay hints between the stages of a `|>`
- [x] `foldingRange`, `selectionRange`
- [x] `documentLink`: from `import` and `open` to the file. No links for strings with the names of files, which the
      server before 0.3.0 had for `source` and `File.open`
- [x] `codeLens` with `codeLens/resolve`: how often a function is used
- [ ] `inlineValue`: comes with the debugger, see [ROADMAP-DAP.md](ROADMAP-DAP.md)

## Changes

- [x] `codeAction`: a quick fix for each diagnostic with a certain correction, the same that `endo check --fix` writes
- [x] `formatting`, `rangeFormatting`, `onTypeFormatting` for a line break and `|`
- [ ] Formatting by the `.endo-format` of the folder
- [ ] Refactorings (`refactor.extract`, `refactor.inline`), `source.organizeImports`, `source.fixAll`

## The protocol

- [ ] `$/cancelRequest`, `$/setTrace`
- [ ] Progress of long searches (`window/workDoneProgress`)
- [ ] `workspace/didChangeWorkspaceFolders`, `workspace/configuration`
- [ ] Diagnostics on request (`textDocument/diagnostic`)

`declaration`, `implementation` and the type hierarchy have no meaning in Endo.

## VS Code extension (`editors/vscode`)

- [x] Language registration, TextMate grammar, snippets, brackets and folding markers
- [x] Starts `endo --lsp`; settings `endo.path`, `endo.lsp.enable` and `endo.lsp.trace`
- [x] Shows the places behind a code lens
