# WebAssembly Compilation

Compiling a script to WebAssembly is not available for a while. To run WebAssembly files that other compilers made, see
[WebAssembly Programs](webassembly-programs.md).

`endo -o FILE script.endo` and `--wasm-no-tail-call` are gone. Each prints one line and ends with
exit code 1. The ticket is [endo#206](https://github.com/contour-terminal/endo/issues/206).

Until then, run a script with Endo itself:

```bash
endo script.endo
```
