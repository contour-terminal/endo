---
title: Endo vs Other Shells
description: How Endo compares to Bash, Fish, Nushell, Elvish, and Zsh.
---

# How Endo Compares

Endo combines **shell commands as you know them** with **F#-inspired functional
programming**. This page compares it with other shells to help you decide if it fits
your workflow.

## Quick Comparison

| Feature | Endo | Bash | Fish | Nushell | Elvish |
|---------|------|------|------|---------|--------|
| Bash compatibility | :material-approximately-equal: Commands, not scripts | :material-check-bold: Native | :material-close: Own syntax | :material-close: Own syntax | :material-close: Own syntax |
| Structured data | :material-check-bold: Typed records | :material-close: Text | :material-close: Text | :material-check-bold: Tables | :material-approximately-equal: Values |
| Type system | :material-check-bold: Static, inferred | :material-close: | :material-close: | :material-approximately-equal: Dynamic | :material-approximately-equal: Dynamic |
| Proofs before a script runs | :material-check-bold: [Contracts, Z3](safety.md) | :material-close: | :material-close: | :material-close: | :material-close: |
| Pattern matching | :material-check-bold: Full ADTs | :material-approximately-equal: case/glob | :material-close: | :material-approximately-equal: match | :material-close: |
| LSP support | :material-approximately-equal: Basic | :material-approximately-equal: External | :material-close: | :material-approximately-equal: Basic | :material-approximately-equal: Built-in |
| Tab completion | :material-check-bold: Type-aware | :material-approximately-equal: Basic | :material-check-bold: Rich | :material-check-bold: Rich | :material-approximately-equal: Basic |
| Syntax highlighting | :material-check-bold: | :material-close: | :material-check-bold: | :material-check-bold: | :material-check-bold: |
| Windows | :material-check-bold: Native | :material-approximately-equal: WSL/Git Bash | :material-approximately-equal: WSL | :material-check-bold: | :material-approximately-equal: Experimental |
| Debugging | :material-check-bold: [DAP](debugging.md) | :material-approximately-equal: bashdb + DAP | :material-close: | :material-close: | :material-close: |
| Maturity | :material-new-box: 0.3.0 | :material-check-bold: 35+ years | :material-check-bold: 21+ years | :material-approximately-equal: ~7 years | :material-approximately-equal: ~8 years |

## Endo vs Nushell

Nushell is the closest comparison. Both shells embrace structured data pipelines over
plain text. The key differences:

**Where Endo differs:**

- **Proven scripts.** `endo FILE` runs a script only if it is proven that no contract, index or number in it can go
  wrong. See [Safety](safety.md).
- **Familiar commands.** At the prompt, commands, pipes, redirects, `&&`/`||`, globs and job
  control are written as in other shells. Bash scripts do not run: a `.endo` file is in Endo's own
  language. Nushell uses its own command syntax.
- **F#-like syntax.** Expressions look like F# (familiar to ML, OCaml, Haskell developers). It is
  not F#: types are checked before anything runs, and a script states what it does to the world
  outside.
- **Algebraic data types.** Full records, discriminated unions, Option/Result types with
  pattern matching and exhaustiveness checking.
- **Language server.** Error messages, hover, completion, go-to-definition, references, rename and formatting.
- **Type inference.** Most types need not be written; exported definitions of a module do.

**Where Nushell excels:**

- **Larger community and ecosystem.** More plugins, themes, and documentation.
- **More data formats.** Native support for CSV, JSON, TOML, YAML, SQLite, and more.
- **More mature.** Several years of production use and bug fixes.

## Endo vs Fish

Fish is known for its excellent interactive experience. Both shells prioritize user
experience, but they take different approaches:

**Where Endo differs:**

- **Structured pipelines.** Endo's `|>` pipe carries typed values, not text. Commands like
  `ls` return records that you can filter, map, and sort with type safety.
- **Pattern matching.** Match expressions with guards, destructuring, and algebraic types.
- **F# expressions.** Let bindings, lambdas, currying, partial application, and composition
  operators at your prompt.
- **Editor support.** Error messages, hover, completion and go-to-definition for `.endo` files.

**Where Fish excels:**

- **Mature ecosystem.** Thousands of plugins (Fisher, Oh My Fish) and community themes.
- **Wider platform support.** Tested extensively on all platforms.
- **Larger community.** More Stack Overflow answers, tutorials, and blog posts.
- **Simpler learning curve.** Fish's syntax is easy to pick up without functional
  programming knowledge.

## Endo vs Bash / Zsh

Bash is the default shell on most systems. Zsh adds interactive improvements. Endo builds
on their foundation:

**Where Endo differs:**

- **Functional programming layer.** F# expressions, pattern matching, algebraic types,
  and typed pipelines -- without leaving the shell.
- **Structured output.** Builtins like `ls` and `ps` return typed records instead of
  formatted text.
- **Editor support.** A language server with diagnostics, hover, completion, go-to-definition,
  references, rename and formatting.
- **Explicit error handling.** Result/Option types with `?` propagation; a failed command in a
  script ends it unless it is handled.
- **Type inference.** Automatic type deduction with optional annotations.

**Where Bash/Zsh excel:**

- **Universal availability.** Bash is pre-installed on virtually every Unix system.
- **Massive script ecosystem.** Decades of scripts, tutorials, and tooling.
- **Battle-tested.** Extremely well-understood behavior in production environments.
- **Zero learning curve** for anyone who has used a terminal before.

## When to Choose Endo

Endo is a great fit if you:

- Want scripts that are proven before they run, so that they do not stop half way
- Want mistakes reported before a line or script runs, with the types checked
- Want functional programming at your prompt without leaving shell mode
- Prefer typed pipelines over text-parsing chains
- Are comfortable with F#, OCaml, Haskell, or similar syntax
- Want a single shell that works on Linux, macOS, and Windows

## When to Choose Something Else

- **Need your Bash scripts to run unchanged?** Stick with Bash or Zsh.
- **Want the largest community and plugin ecosystem?** Choose Fish or Zsh.
- **Need the most data format support?** Choose Nushell.
- **Want the most battle-tested option?** Bash has 35+ years of production use.
- **Prefer minimal learning curve?** Fish is friendlier for non-programmers.

Endo is new, and its language has changed with version 0.3.0. It does not yet have the ecosystem depth of more established shells.
