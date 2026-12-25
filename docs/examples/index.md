# Examples

Explore Endo through practical examples, organized by complexity.

## Safe Before It Runs

What sets Endo apart: a script is [proven](../safety.md) before it starts. **Start with
[Proven Programs](safety.md)**, which also shows what Endo says when something is wrong.

| Example | What is proven |
|---------|----------------|
| [Transfer](safety.md#a-transfer-that-loses-nothing) | no cent gets lost between two accounts |
| [Discount](safety.md#a-price-that-stays-right) | a price stays between nothing and what it was |
| [Binary search](safety.md#a-search-that-always-ends) | it ends, stays inside of the list, and finds the right place |
| [Owned job](safety.md#a-job-that-is-finished-exactly-once) | each job is finished exactly once |
| [Effects](safety.md#a-script-that-says-what-it-does) | a script does nothing that it does not say |

## Systems and Threads

Memory and threads without the usual mistakes. **All of these are on one page, [Systems Programming](systems.md)**, and most
of them run in the browser.

| Example | What it shows |
|---------|---------------|
| [Device](systems.md#a-device-that-is-always-switched-off) | a value with one owner, closed exactly once |
| [Pixels](systems.md#pixels-in-place) | a buffer that changes in place |
| [Four threads](systems.md#one-buffer-four-threads) | threads share a buffer without a copy |
| [Lock](systems.md#one-value-many-threads) and [Atomic](systems.md#counting-without-a-lock) | threads change something together |
| [Copy](systems.md#copying-a-file) | the bytes of a file |

## Beginner

Get started with the basics of Endo's syntax and features.

| Example | Description |
|---------|-------------|
| [Basics](basics.md) | Variables, strings, basic operations |
| [FizzBuzz](fizzbuzz.md) | Classic programming exercise in Endo |
| [Temperature](temperature.md) | Temperature conversion functions |
| [Floats](floats.md) | Working with floating-point numbers |

## Intermediate

Explore Endo's functional programming features.

| Example | Description |
|---------|-------------|
| [Functions](functions.md) | Function definitions, closures, composition |
| [Pattern Matching](pattern-matching.md) | Match expressions and destructuring |
| [Tuples](tuples.md) | Tuple creation and destructuring |
| [Records](records.md) | Record types and field access |
| [Union Fields](union-fields.md) | Named union fields with dot-access |
| [Properties](properties.md) | Computed properties and dot-access |
| [Type Annotations](type-annotations.md) | Optional type annotations |

## Advanced

Master advanced patterns and real-world applications.

| Example | Description |
|---------|-------------|
| [Recursion](recursion.md) | Recursive functions and tail-call optimization |
| [Options & Results](options-and-results.md) | Safe value handling with Option and Result types |
| [Validation](validation.md) | Input validation with Result types |
| [Calculator](calculator.md) | Expression parser and evaluator |
| [Fetch](fetch.md) | HTTP requests and JSON processing |
