---
title: Playground
description: Write Endo programs and run them in the browser.
---

# Playground

Write a program and run it, here in the browser. Nothing is sent anywhere: Endo's compiler runs in this page as
WebAssembly, and so does your program.

<div id="endo-playground"><p>The playground needs JavaScript.</p></div>

Ctrl+Enter, or Cmd+Enter on a Mac, runs the program too. A click on a mistake selects its place.
Share puts the program into the address of this page, for somebody else to open; no server gets to see it.

## What is different here

- Nothing is [proven](safety.md) here: the playground has no prover yet. An installed `endo` does not start a script
  that can go wrong; the playground starts it, and checks contracts, numbers and indices while it runs.
- Apart from that, a program is checked, compiled and run as `endo` does it. The tests of Endo that need no system run
  on the playground too.
- The colours are those of an editor with the [language server](language-server.md): by what each name means, and not
  by how it is written.
- A browser has no system for programs. So there are no commands such as `& ls`, no files, processes, environment
  or network. `rand`, `sleep`, `time` and `DateTime.now` are missing for now. The playground says what is missing,
  and does not start the program.
- It is a program in one file: there are no imports of other files, and no prompt that keeps your definitions.
- Stop ends the program at once, without its cleanup.
- It needs Chrome or Edge 137, Firefox 131 or Safari 18.4, or a newer version of them.

For everything else, [install Endo](getting-started.md).
