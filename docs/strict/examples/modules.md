# Modules

Organizing code into reusable modules with `import`, `open`, and inline `module` definitions.

```endo
uses console

// Inline module definitions
module Math =
    let square (x: bigint): bigint = x * x
    let cube (x: bigint): bigint = x * x * x

module Utils =
    let double (x: bigint): bigint = x * 2
    let inc (x: bigint): bigint = x + 1

// Qualified access: Module.function
println (Math.square 5)
# => 25
println (Math.cube 3)
# => 27
println (Utils.double 10)
# => 20

// Chaining calls across modules
println (Utils.inc (Math.square 4))
# => 17
```

## Key Techniques

- **Inline modules** are defined with `module Name = ...` (indentation-based scoping). The module name must be PascalCase.
- **Qualified access** uses `Module.function` syntax to call functions from a specific module. This avoids name collisions between modules.
- **File-based modules** work the same way: a file named `Math.endo` becomes module `Math`. Use `import Math` to load it, then access members with `Math.square 5`. A module has no `uses` line, and its top-level code must be pure, so importing it does nothing. Everything it defines is exported unless it is `private`, and exported functions spell out their types and effects.
- **`open`** brings all module names into the current scope so you can call `square 5` directly without the `Math.` prefix. `open Math with (square)` selectively imports only listed names.
- **Import-once**: At the prompt, a module is read once for the life of the shell, no matter how many times it is imported or opened.
- **Shell harmony**: at the prompt, `import` with a PascalCase name, `open` with the name of a module in scope, and `module X =` are module syntax. `import requests` or `open file.txt` are still commands.

## See Also

- [Modules & Imports](../language/modules-and-imports.md)
- [Functions](../language/functions.md)
- [Variables & Bindings](../language/variables-and-bindings.md)
