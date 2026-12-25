# Examples

Start with `proven_transfer.endo`, `proven_discount.endo` and `verified_search.endo`: Endo proves their contracts before it
runs them.

Run one with `endo FILE`, such as `endo basics.endo`. `fetch.endo` needs the network and downloads a large file.

If you know them from before the language became strict, some print other things now:

- `calculator.endo` shows `10 / 0 = no result` instead of `0`.
- `recursion.endo` shows `5! = Some 120` instead of `120`, since `None` stands for a result that does not fit.
- A float keeps its point (`4.0`, not `4`), text inside a record has quotes, and a value of a union prints as it is
  written: `Circle 42`, not `Circle(radius: 42)`.
