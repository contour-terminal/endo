---
title: Playground
description: Write Endo programs and run them in the browser.
---

# Playground

Write a program and run it, here in the browser. Nothing is sent anywhere: Endo's compiler runs in this page as
WebAssembly, and so does your program.

<div id="endo-playground"><p>The playground needs JavaScript.</p></div>

Ctrl+Enter, or Cmd+Enter on a Mac, runs the program too. A click on the place of a mistake selects it.

## What is different here

- A program is checked, compiled and run as `endo` does it. The tests of Endo that need no system run on the
  playground too.
- A browser has no system for programs. So there are no commands such as `& ls`, no files, processes, environment,
  clock or network. The playground says which function is missing, and does not start the program.
- It is a program in one file: there are no imports of other files, and no prompt that keeps your definitions.
- Stop ends the program at once, without its cleanup.
- It needs Chrome or Edge 137, Firefox 131 or Safari 18.4, or a newer version of them.

For everything else, [install Endo](getting-started.md).
