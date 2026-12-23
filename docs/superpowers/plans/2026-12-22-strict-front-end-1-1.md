# Strict Front End 1.1 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** `endo check file.endo` parses the whole strict language, fully checks its plain types, and
produces the typed tree that the Isoline port generates code from.

**Architecture:** Two new libraries that never see CoreVM. `endo-typedtree` holds the tree, its validator
and its text form. `endo-frontend` holds the strict parser, the built-in catalogue and the checker, and
lowers checked files to a typed tree. A new `endo check` command and a new endo-test mode use them. Today's
pipeline is not touched.

**Tech Stack:** C++23, CMake presets, Catch2, endo-test, the existing `Lexer`.

**Spec:** `docs/superpowers/specs/2026-12-22-strict-verified-language-design.md` ("the spec"). This plan is
its step 1.1. Plans 1.2 (effects, commands) and 1.3 (contracts, dependent types) follow.

## Global Constraints

- Do not change `src/CoreVM/`, `src/endo-language/codegen/`, `CompileToIR.*`, `CompileToWasm.*`,
  `wasm_bridge.cpp`, or how `src/shell/` runs programs. Tell the `endo-isoline` session before changing
  `src/endo-language/{parser,ast,lexer,types,builtins}/`.
- `endo-typedtree` and `endo-frontend` must not link or include CoreVM.
- Existing scripts and tests behave exactly as before. The main branch stays green.
- `AGENT.md` applies: `std::expected` for fallible operations, no C-style loops, no exceptions for expected
  failures, Doxygen on public declarations, `CamelCase` constants without `k`, no `NOLINT`, warnings are
  errors, dependencies injected through constructors, tables instead of repeated branches, `clang-format`.
- File access goes through `core::platform::FileSystem`.
- No new third-party dependencies. Z3 is not part of this plan.
- Every commit message ends with `Signed-off-by: Christian Parpart <christian@parpart.family>`.
- Error texts name the replacement where the spec names one.
- Every new target calls `enable_sanitizers()` and `enable_clang_tidy()`, like `src/endo-language/CMakeLists.txt`.
- Expressions, patterns and types are at most 256 levels deep, counted when a node is created; beyond that, one error
  `nested too deeply, split this expression`. All later steps may then recurse. Lists and `elif` chains are flat.

**Setup.** Work in a new worktree on branch `feature/strict-front-end`, created from
`docs/strict-verified-language-design`, and merge `master` (`e189be0a` or later, with core-cpp 0.27) into it.
Never rebase the design branch; the port has merged it. On this Mac:

```bash
export PATH=/opt/homebrew/opt/llvm@23/bin:$PATH
cmake --preset clang-debug -DENABLE_CLANG_TIDY=OFF
```

`check-doc-snippets` is reported to fail on this Mac before any change; record the baseline of the full test run
first and compare with it. clang-tidy runs in CI only, so push each Part and wait for CI before calling it done.

"Run test X" below means:
`cmake --build --preset clang-debug --target X && ctest --preset clang-debug -R '^X$' --output-on-failure`.

## Review Focus

1. **Line endings and invisible characters**: a file with CRLF line endings, a UTF-8 byte order mark or tab
   indentation. CRLF and the mark must parse like a plain file; a tab in indentation must give one clear error.
   Task 5.
2. **Very deep or long input**, as generated code can have: 10,000 open parentheses, `1 + 1 + …` with 10,000 terms
   or 10,000 `elif`s must give an error or work, never a stack overflow. A list literal with 10,000 elements works.
   Tasks 5 and 13.
3. **The smallest `i64`**: `-9223372036854775808` is valid, `9223372036854775808` is not, and `n-1`, `n - 1`
   and `f -1` must mean subtraction, subtraction and a call. Tasks 5 and 11.
4. **One mistake, one error**: a misspelt name used twenty times must not bury the cause, and a syntax error in
   one function must not hide type errors in the next. Tasks 5, 10 and 11.
5. **Imports on macOS and Windows**: `import sshHosts` must not find `SshHosts.endo` just because the file
   system ignores case; a missing or circular import names the files involved. Task 10.

## Files

| Path | Responsibility |
|---|---|
| `docs/internals/typed-tree.md` | The interface agreed with the port |
| `src/typedtree/Types.hpp`, `.cpp` | Interned types |
| `src/typedtree/Tree.hpp`, `.cpp` | Nodes, functions, bindings, marks |
| `src/typedtree/Validator.hpp`, `.cpp` | Rules every tree must meet |
| `src/typedtree/Text.hpp`, `.cpp` | Text form, both ways |
| `src/frontend/Diagnostic.hpp` | Diagnostics, used by parser and checker |
| `src/frontend/syntax/Syntax.hpp` | The strict syntax tree |
| `src/frontend/syntax/Parser.hpp`, `ParserExpr.cpp`, `ParserDecl.cpp`, `ParserPattern.cpp`, `ParserType.cpp`, `ParserCommand.cpp` | The strict parser |
| `src/frontend/catalogue/Catalogue.hpp`, `.cpp` | Built-ins and their plain types |
| `src/runtime/library/Natives.endoi`, `Prelude.endo`, `Seq.endo` | Signatures of system functions, and library functions written in Endo |
| `src/frontend/check/FileKind.*`, `Modules.*`, `Resolver.*`, `Inference.*`, `Exhaustiveness.*`, `Rules.*`, `Lowering.*`, `Checker.*` | The checker, one step per file |
| `src/shell/CheckCommand.hpp`, `.cpp` | `endo check` |
| `tests-strict/` | `.endo` tests in the strict language |

Tests sit next to their source as `*_test.cpp`.

---

## Part A: the typed tree (merged first, on its own)

### Task 1: Interface document

**Files:**
- Create: `docs/internals/typed-tree.md`
- Modify: `mkdocs.yml` (new last nav entry `Internals: internals/typed-tree.md`)

**Interfaces:**
- Consumes: the spec's section "The typed tree".
- Produces: the document that Tasks 2, 3 and 11 implement. Tables below are its starting content.

- [ ] **Step 1: Write the document** with these sections: Purpose; Types; Names; Functions and calls;
  Expressions; Patterns; Marks; Meaning; Text form; Changing this document. It must contain these decisions:

  **Types** are interned; two types are equal exactly if their ids are. Kinds: `i8 i16 i32 i64 u8 u16 u32
  u64 f32 f64 bigint bool str unit`, type variable (numbered per function), function (one parameter, one
  result, curried), `list`, `option`, `result`, tuple, `ref`, `lazy`, `seq`, named type with arguments. A named type
  is identified by module and name; built-in ones such as `Error` have the module `builtin`. Each generic of a
  function lists its restrictions: `comparable`, `ordered`, `functionFree`. Plan 1.3 adds conditions and value
  parameters.

  **Names** are one of: local (number unique in its function), top-level binding (number unique in the file),
  import (module and name), built-in (catalogue name). A top-level binding is immutable or mutable, and has
  `outlivesCommand`, which is false in every file and used by the prompt later.

  **Imports.** The tree lists every imported or built-in function and type it uses: functions with type, number of
  parameters and generics; types with their full declaration, fields and cases in order, and for a disposable type the
  function that closes it. A tree can be validated and compiled without any other file.

  **Order.** `main` holds the top-level statements. `(initTopLevel <binding>)` stands where a binding that is not a
  function gets its value, in modules too. Imported modules initialise once, dependencies first, otherwise in the
  order of the import lines.

  **Calls**

  | Node | Meaning |
  |---|---|
  | `callDirect` | known function, exactly as many arguments as its definition has parameters, type arguments listed |
  | `partial` | known function, fewer arguments; runs nothing |
  | `callIndirect` | function value and its arguments, one or more; generated code compares counts. Applying the result of a call to further arguments is this node around `callDirect` |

  `callDirect` and `callIndirect` carry `tail`. A call is no tail call inside a scope with cleanup, or in the body of
  `tryWith` or `tryFinally`; in a handler of `tryWith` it can be one. A function or lambda has its parameter count as
  written, and lists its captured locals. `let h x = fun y -> …` has one parameter. `letRec` binds a group of lambdas
  that may use each other, for recursion inside functions.

  **Expressions** (besides calls): `int`, `float`, `string`, `bool`, `unit`, `local`, `topLevel`, `import`,
  `builtin`, `lambda`, `letRec`, `arith`, `negate`, `compare`, `and`, `or`, `not`, `convert`, `index`, `block`, `let`,
  `initTopLevel`, `assign`, `newRef`, `readRef`, `writeRef`, `if`, `match`, `while`, `forList`, `forRange`, `forSeq`,
  `break`, `continue`, `tuple`, `list`, `record`, `updateRecord`, `case`, `field`, `lazy`, `seq`, `yield`, `yieldAll`,
  `tryWith`, `tryFinally`, `exitWith`, `unreachable`.
  - `case` builds union cases, `Some`, `None`, `Ok`, `Error` and `::`. `list` is a literal with any number of elements.
  - `let` is a statement inside a `block`: it binds a local for the rest of that block and has no body of its own.
  - `block` lists what to close at its end as pairs of local and closing function, in binding order; they are closed in
    reverse, and a local that an early exit skipped is not closed.
  - Each `tryWith` has a number unique in its function. `exitWith` leaves with an `Error` or `None` to a named target:
    `(try n)` or `function`, through all cleanup in between. A lambda is a function of its own. A handler's own exits go
    past its `tryWith`. A handler never sees errors from inside called functions.
  - `forRange` includes both ends, never overflows and has no mark; step 0 gives no iterations.
  - `yield` may stand anywhere in a `seq` body, also in loops and `match`, but not in a lambda inside it. The body is
    pure, so whether a second traversal runs it again is open.

  **What the surface language turns into:** `+` on `str` and `$"…"` become calls of the built-ins `concat` and `format`;
  `@` calls `append`; `[a..b]` calls `range`; `5MB` and `1.5h` call `Size.fromBytes` and `TimeSpan.fromMilliseconds` with
  the computed whole number; `let export X = e` is a binding followed by a call of `Env.set`; a property is one or two
  functions; an inline module's bindings are top-level bindings named `Module.name`.

  **Patterns:** `wildcard`, `bind <local>`, `literal`, `tuple`, `list` (exact length), `cons`, `record` (listed fields
  only), `case`, `or`, `as`. All alternatives of `or` bind the same locals. An arm has a pattern, an optional guard and
  a body. Matches in a tree are always exhaustive.

  **Marks:** `overflow`, `divisionByZero`, `index`, `narrowing`, `shiftAmount`, `negativeExponent`, `unreachable`.
  Numbered from 0 in the order of a depth-first walk that visits a node before its children. The separate table of proof
  results maps a mark to `open`, `proven` or `keepCheck`; a mark not listed is `open`. Integer `/` has the marks
  `divisionByZero` and, for signed types, `overflow`; `%` has only `divisionByZero`. `convert` has a mark only if it
  narrows. A call of a built-in has the marks its catalogue entry declares, such as `shiftAmount` for `shiftLeft`.

  **Unchecked clauses.** Each function has a list `notChecked` of the kinds of clauses the tree leaves out (`uses`,
  `requires`, `where`, …). The port refuses to compile a function whose list is not empty.

  **Meaning:** operands and arguments are evaluated left to right, the function before its arguments; `and` and
  `or` stop early; integer arithmetic without a failing mark is exact; `/` rounds toward zero; `%` takes the
  sign of the left operand; `match` tries arms in order; records evaluate fields as written. `compare` on `str` goes by
  UTF-8 bytes; `nan` equals nothing, also inside lists. Calls that build a list or string are never dropped. Printing:
  integers in decimal, floats in the shortest form that reads back equal and always with a `.` or exponent,
  `true`/`false`, strings unquoted at the top and quoted inside other values, lists as `[1; 2]`, tuples as `(1, 2)`,
  records as `{ name = "a"; age = 1 }`, cases as `Some 1`, `Circle 5.0`.

  **Changing this document:** a pull request of its own, agreed by both sessions, that raises the version
  number in the text form.

- [ ] **Step 2: Add the golden example.** The text form of `let inc x = x + 1` followed by `println (inc 41)`
  in `inc.endo`, verbatim in the document and in `src/typedtree/testdata/inc.tree`:

  ```
  (tree 1 "inc.endo" script
    (types
      (0 i64)
      (1 (fun 0 0))
      (2 unit)
      (3 (var 0))
      (4 (fun 3 2)))
    (uses
      (builtin "println" (type 4) (arity 1) (generics ())))
    (function 0 "inc" (type 1) (arity 1) (generics) (params (0 "x" 0)) (captures) (notChecked)
      (arith add 0 @1:13-1:18 (marks (0 overflow))
        (local 0 0 @1:13-1:14)
        (int 1 0 @1:17-1:18)))
    (main
      (callDirect (builtin "println") 2 @2:1-2:17 (typeArgs 0)
        (callDirect (topLevel 0) 0 @2:10-2:16 (typeArgs)
          (int 41 0 @2:14-2:16)))))
  ```

  Rules to state: every expression is `(kind payload type @range children…)`; `tail` follows the range where it
  applies; `(generics (comparable))` has one entry per generic; lines and columns start at 1, columns count Unicode
  characters, and the end column is one past the last character. The writer numbers types, locals, bindings and marks
  anew: types in the order in which functions, then `main`, first mention them, with parts before wholes, then those
  only mentioned in `uses`. Strings use the escapes `\n \t \r \" \\ \u{…}`; `;` starts a comment.

- [ ] **Step 3: Check** that `python3 scripts/check-doc-snippets.py docs/internals/typed-tree.md` finds no
  `endo` block to run. Commit: `docs: define the typed tree interface`.

- [ ] **Step 4: Gate.** Send the document to the `endo-isoline` session and ask for agreement or changes. Record
  the agreed changes in the document and commit. **Do not start Task 2 before it agrees.** It has already commented on a
  draft, and those points are in the text above. Where the agreed document differs from this plan, the document wins.

### Task 2: Tree, types and validator

**Files:**
- Create: `src/typedtree/{CMakeLists.txt,Types.hpp,Types.cpp,Tree.hpp,Tree.cpp,Validator.hpp,Validator.cpp,Validator_test.cpp,Types_test.cpp}`
- Modify: `src/CMakeLists.txt` (add `typedtree` before `endo-language`, also under Emscripten)

**Interfaces:**
- Produces, in namespace `endo::typedtree`:

  ```cpp
  struct SourceRange { uint32_t line, column, endLine, endColumn; };
  enum class TypeId : uint32_t {};
  enum class ExprId : uint32_t {};
  enum class LocalId : uint32_t {};
  enum class BindingId : uint32_t {};
  enum class TypeDeclId : uint32_t {};
  enum class MarkId : uint32_t {};

  enum class FileKind : uint8_t { Script, Module, Session };
  enum class MarkKind : uint8_t { Overflow, DivisionByZero, Index, Narrowing, ShiftAmount, NegativeExponent, Unreachable };
  enum class MarkState : uint8_t { Open, Proven, KeepCheck };

  class TypeTable
  {
    public:
      TypeId intern(Type type);                               // same structure, same id
      [[nodiscard]] Type const& operator[](TypeId id) const;
      [[nodiscard]] std::size_t size() const noexcept;
  };

  struct Mark { MarkKind kind; SourceRange range; };
  using ProofTable = std::unordered_map<MarkId, MarkState>;   // a mark not listed is Open
  enum class Constraint : uint8_t { Comparable, Ordered, FunctionFree };

  class Tree                                                  // owns everything, movable, not copyable
  {
    public:
      Tree(std::string fileName, FileKind kind);
      ExprId addExpr(Expr expr);
      MarkId addMark(Mark mark);
      BindingId addBinding(Binding binding);
      TypeDeclId addTypeDecl(TypeDecl decl);
      void useFunction(UsedFunction function);              // name, type, arity, generics, marks its call carries
      void useType(UsedType type);                          // module, name, declaration, closing function
      // const accessors: types(), expr(id), mark(id), marks(), bindings(), typeDecls(), usedFunctions(), usedTypes(),
      // main(), fileName(), kind()
      TypeTable& types() noexcept;
      void setMain(std::vector<ExprId> statements);
  };

  struct ValidationError { std::string message; std::optional<ExprId> where; };
  [[nodiscard]] std::vector<ValidationError> validate(Tree const& tree);
  ```

  `Type` and `Expr` hold a `std::variant` with one struct per kind in the interface document; `Expr` also has
  `TypeId type` and `SourceRange range`. `Binding` has `name`, `type`, `isMutable`, `outlivesCommand`,
  `isPrivate` and either a `Function` or an initial `ExprId`.

- [ ] **Step 1: Write failing tests.** `Types_test.cpp`: interning `list<i64>` twice gives one id;
  `i64 -> i64 -> i64` equals `i64 -> (i64 -> i64)`. `Validator_test.cpp`: the hand-built `inc` tree has no errors;
  and one test each for these, checking the message contains the quoted text:

  | Broken tree | Message contains |
  |---|---|
  | `callDirect` with 2 arguments to a function with 1 parameter | `expects 1 argument, got 2` |
  | `arith add` with operands `i64` and `u8` | `operands have different types` |
  | `arith add` on `i64` without an overflow mark | `missing mark overflow` |
  | a local used outside its scope | `unknown local` |
  | the same mark on two expressions | `used twice` |
  | a lambda using an outer local missing from its captures | `not captured` |
  | `if` whose branches have different types | `branches have different types` |
  | an expression used as a child of two parents | `more than one parent` |
  | a call of an import or built-in that is not listed | `not listed in uses` |
  | `initTopLevel` missing or repeated for a binding with a value | `initialised` |
  | `exitWith (try 3)` outside that `tryWith` | `unknown target` |
  | a call marked `tail` in a `tryWith` body | `cannot be a tail call` |

- [ ] **Step 2: Run test `test-endo-typedtree`.** Expected: does not build, `Tree.hpp` missing.
- [ ] **Step 3: Implement.** Targets `endo-typedtree` (static, links `core::base` only) and
  `test-endo-typedtree`. The validator walks from `main` and every binding with an explicit stack, so deep trees
  cannot overflow the C++ stack. Which marks a node must have comes from one table keyed by node, operator and type
  class, plus the marks declared by a called `UsedFunction`; Task 13 uses the same function,
  `std::vector<MarkKind> requiredMarks(Tree const& tree, Expr const& expr)`.
- [ ] **Step 4: Run test `test-endo-typedtree`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(typedtree): add the typed tree and its validator`.

### Task 3: Text form

**Files:**
- Create: `src/typedtree/{Text.hpp,Text.cpp,Text_test.cpp}`, `src/typedtree/testdata/{inc,shapes,loops,cleanup}.tree`,
  `.gitattributes` with `*.tree text eol=lf`

**Interfaces:**
- Consumes: Task 2.
- Produces:

  ```cpp
  struct TextError { std::string message; uint32_t line; uint32_t column; };
  [[nodiscard]] std::string toText(Tree const& tree);
  /// Reads and validates; a tree that validate() rejects is an error.
  [[nodiscard]] std::expected<Tree, std::vector<TextError>> fromText(std::string_view text);
  ```

- [ ] **Step 1: Write failing tests.**
  - `toText(fromText(file))` equals the file byte for byte for all four golden files. `shapes` covers a generic
    union, records, `match` with guard and nested patterns; `loops` covers `while`, the three `for` kinds,
    `break`, `ref` and lambdas with captures; `cleanup` covers `block` with cleanup, `tryWith`, `tryFinally`,
    `exitWith` and `unreachable`. Next to each stands the strict source it belongs to, `shapes.endo` and so on, which
    Task 13 compiles and compares.
  - A test that fails if a node kind appears in no golden file.
  - `fromText("(tree 2 …")` gives `unsupported version 2`; an unclosed parenthesis gives an error with line and
    column; an unknown kind `(frobnicate …)` gives `unknown node 'frobnicate'`; a tree with a missing mark gives
    the validator's message; 100,000 nested parentheses give `nested too deeply`, not a crash.
- [ ] **Step 2: Run test `test-endo-typedtree`.** Expected: FAIL.
- [ ] **Step 3: Implement** with one table that maps each node kind to its name and payload fields, used by writer
  and reader. Nesting limit: 1,000.
- [ ] **Step 4: Run test `test-endo-typedtree`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(typedtree): add the text form`. **Part A ends here:** run the full `ctest --preset
  clang-debug`, then ask the owner to open the pull request. Tell `endo-isoline` when it is merged.

---

## Part B: the strict parser

### Task 4: Frontend library, lexer target, diagnostics

**Files:**
- Create: `src/frontend/{CMakeLists.txt,Diagnostic.hpp,Diagnostic.cpp,Diagnostic_test.cpp}`
- Modify: `src/endo-language/CMakeLists.txt` (move the five `lexer/` files into a static library `endo-lexer`
  linking `core::base unicode::unicode`; `endo` links it publicly), `src/CMakeLists.txt`,
  `src/endo-language/lexer/Lexer.hpp` (constructor)

**Interfaces:**
- Produces:

  ```cpp
  // Lexer.hpp. Both defaults keep today's behaviour.
  enum class LexerStart : uint8_t { Shell, FSharp };          // mode in which the first token is read
  enum class TickMeaning : uint8_t { Guess, String, TypeName };   // what ' starts in F# mode; Guess is today's rule
  explicit Lexer(std::unique_ptr<Source> source, bool collectComments = false, LexerStart start = LexerStart::Shell);
  void setTickMeaning(TickMeaning meaning) noexcept;          // applies from the next token that is read

  namespace endo::frontend {
  using typedtree::SourceRange;
  enum class Severity : uint8_t { Error, Warning, Note };
  struct Diagnostic { Severity severity; std::string message; std::string file; SourceRange range; std::string hint; };
  class Diagnostics            // collects for one file, keeps order
  {
    public:
      explicit Diagnostics(std::string file);
      void error(SourceRange range, std::string message, std::string hint = {});
      void warning(SourceRange range, std::string message, std::string hint = {});
      void note(SourceRange range, std::string message);
      [[nodiscard]] bool hasErrors() const noexcept;
      [[nodiscard]] std::span<Diagnostic const> all() const noexcept;
  };
  /// The layout shown in the spec: message, source line, caret line, optional `fix:` line.
  [[nodiscard]] std::string formatDiagnostic(Diagnostic const& diagnostic, std::string_view source);
  }
  ```

- [ ] **Step 1: Write failing tests.** `Lexer("a + b", false, LexerStart::FSharp)` gives `Identifier Plus
  Identifier`. With `TickMeaning::String`, `'hello world'` is one `String`; with `TypeName`, `'n` is a `TypeVar`; with
  neither set, today's lexer tests pass unchanged. `formatDiagnostic` for an error at 1:9-1:10 in `let x = y` with hint `define y` gives exactly:

  ```
  error: unknown name 'y'
    --> t.endo:1:9
    | let x = y
              ^
    fix: define y
  ```

  The caret stays under the right character when the line contains `ü` or a tab.
- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: does not build.
- [ ] **Step 3: Implement.** Add a CMake check that fails configuring if `CoreVM` is among the link libraries of
  `endo-frontend` or `endo-typedtree`, directly or through another target.
- [ ] **Step 4: Run tests `test-endo-frontend` and `test-endo-language`.** Expected: both PASS.
- [ ] **Step 5: Commit** `feat(frontend): add the strict front end library and diagnostics`.

### Task 5: Expressions, statements and layout

**Files:**
- Create: `src/frontend/syntax/{Syntax.hpp,Parser.hpp,ParserExpr.cpp,ParserExpr_test.cpp,Printer.hpp,Printer.cpp}`

**Interfaces:**
- Produces, in `endo::frontend::syntax`:

  ```cpp
  struct File { std::string name; std::vector<StmtPtr> statements; std::optional<EffectList> uses; };
  /// Always returns what could be parsed; problems are in `diagnostics`.
  [[nodiscard]] File parse(std::string source, std::string fileName, Diagnostics& diagnostics);
  /// Compact, fully parenthesised form for tests: `(+ a (* b c))`.
  [[nodiscard]] std::string print(File const& file);
  ```

  `Expr`, `Stmt`, `Pattern` and `TypeExpr` are structs with a `std::variant` of node structs and a `SourceRange`,
  owned through `std::unique_ptr`. This tree keeps the surface syntax; nothing is desugared.

- [ ] **Step 1: Write failing tests** as a table of source and `print` output:

  | Source | Printed |
  |---|---|
  | `a + b * c` | `(+ a (* b c))` |
  | `2 ** 3 ** 2` | `(** 2 (** 3 2))` |
  | `f x y + 1` | `(+ (call f x y) 1)` |
  | `n-1` and `n - 1` | `(- n 1)` |
  | `f -1` | `(call f -1)` |
  | `xs[i]` | `(index xs i)` |
  | `f [i]` | `(call f (list i))` |
  | `xs \|> filter (_ != 0) \|> map f` | `(\|> (\|> xs (call filter (lambda _ (!= _ 0)))) (call map f))` |
  | `f >> g` | `(>> f g)` |
  | `(g x)?.name ?\| "a"` | `(?\| (?. (call g x) name) "a")` |
  | `$"a{x}b"` | `(interpolate "a" x "b")` |
  | `if a then b elif c then d else e` | `(if a b (if c d e))` |
  | `[for x in xs when p x -> x]` | `(comprehension x xs (call p x) x)` |
  | `{ r with a = 1 }` | `(update r (a 1))` |
  | `5MB`, `1.5h` | `(size 5 MB)`, `(time 1.5 h)` |
  | `a -x` | `(- a x)` |
  | `1 :: 2 :: xs @ ys` | `(:: 1 (:: 2 (@ xs ys)))` |
  | `a == b && c <> d` | `(&& (== a b) (!= c d))` |
  | `r.value <- r.value + 1` | `(<- (. r value) (+ (. r value) 1))` |
  | `'hello world'` | `"hello world"` |

  Layout tests: a function body, `if`/`else`, `match` arms, `while … do` and `for … do` bodies by indentation; a
  pipeline continued with a leading `|>`; a closing `)` on its own line; nested functions.

  Range tests: the range of `x + 1` in `let inc x = x + 1` is 1:13-1:18, with and without a line break after it, and
  columns after `ü` count characters.

  Error tests, checking message and line:

  | Source | Message contains |
  |---|---|
  | `"Hello, $name"` | `use $"Hello, {name}"` |
  | `return 1` | `'return' is not available in files` |
  | `n-a` | nothing here; Task 10 reports the unknown name `n-a` with the hint `write n - a` |
  | a tab in indentation | `use spaces for indentation`, once per file |
  | 10,000 × `(`, and `1 + 1 + …` with 10,000 terms | `nested too deeply`, once |
  | a broken function followed by a correct one | one error, and the second function is in the result |

  The same small program with CRLF line endings, and with a byte order mark, prints the same as without.
- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: FAIL.
- [ ] **Step 3: Implement** with precedence climbing over one table, lowest first: `<-`; `|>` (left); `>>` `<<` (left);
  `||`; `&&`; `::` (right); `@` (left); comparison including `<>`; `..`; `+` `-`; `*` `/` `%`; `**` (right); prefix `!` `-`;
  application; postfix `?` `.` `?.` `[…]`. `?|` follows a postfix expression and takes a whole expression on its right, as in
  `src/endo-language/parser/Parser.cpp:4999`. If today's parser disagrees with this order in a test under `tests/`, the test
  wins; correct the table here.

  Blocks compare token columns with the column of the first token in the block. After an error, skip to the next token at
  column 1. Facts about the lexer to handle here, not in the lexer:
  - It returns `-1` as one `Number`. After an operand that means subtraction, unless there is a space before it and none
    after it. `a -x` with a name is always subtraction.
  - The end position of the last token on a line points into the next line. Clamp it to the end of the line where the token
    begins, except for strings that really span lines.
  - Keywords, `Some`, `None`, `Ok` and `Error` are tokens of their own everywhere, also where a word or type name is meant.
  - A byte order mark sticks to the first identifier; remove it before lexing.
  - Tick meaning is `String` in expressions.
- [ ] **Step 4: Run test `test-endo-frontend`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): parse strict expressions and statements`.

### Task 6: Declarations, patterns, types and clauses

**Files:**
- Create: `src/frontend/syntax/{ParserDecl.cpp,ParserPattern.cpp,ParserType.cpp,ParserDecl_test.cpp}`

**Interfaces:**
- Consumes: Task 5.
- Produces: `FunctionDecl` with `name`, `params`, `returnType`, `clauses` (`uses`, `requires`, `ensures`,
  `decreases`, each with range), `body`, `isRecursive`, `isPrivate`; `TypeDecl` (record, union or alias, with
  parameters and optional `where`); `ModuleDecl`, `ImportStmt`, `OpenStmt`, `PropertyDecl`. Loop nodes get
  `invariant` and `decreases`. All clauses are kept in the syntax tree.

- [ ] **Step 1: Write failing tests.** Every `endo` block of the spec except the one with commands parses without
  diagnostics; `…` in them is replaced by `unreachable`. Tests check the clause lists of `clampIndex`, `average`, `lengthAppend` and `gcd`, and
  the types of `at`, `zipSame`, `Vec` and `Port`. Patterns: every form in `docs/language/pattern-matching.md` that has a
  test under `tests/patterns/` or `tests/match/`. Function types: `(f: (i: i64 where i >= 0) -> str uses net)`.
  `let requires = 1` and `let result = 2` still parse, because the words are reserved only in their positions.
  Errors: `let global x = 1`, `export X`, clauses in the wrong order (`'uses' must come before 'requires'`),
  `type Port = i64` without `where` (`an alias needs a condition`), `x: string` (`use str`). These types parse:
  `Vec<('a, 'b), 'n>`, `list<list<i64>>`, `result<Config, Error>`, `list<(i64 where self > 0)>`; a condition inside `<…>` needs
  parentheses, and without them the error says so.
- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: FAIL.
- [ ] **Step 3: Implement.** In types and clauses, set the tick meaning to `TypeName` before reading past the `:`, `<` or
  clause word, and back to `String` afterwards; single-quoted strings are not available there. In types, split the tokens
  `<(` and `>>` with `pushBackToken`.
- [ ] **Step 4: Run test `test-endo-frontend`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): parse strict declarations, types and clauses`.

### Task 7: Commands, and prompt syntax that files reject

**Files:**
- Create: `src/frontend/syntax/{ParserCommand.cpp,ParserCommand_test.cpp}`

**Interfaces:**
- Produces: `CommandExpr { std::vector<EnvBinding> env; std::vector<Stage> stages; }`, where a `Stage` is either a
  command word list with redirects or a function expression, and records whether the name was quoted or a path.

- [ ] **Step 1: Write failing tests.** Accepted: all command examples in the spec's section "Files and the prompt",
  plus `& cmd > out.txt 2>&1`, `& { A = "1" } cmd`, `& cmd ...args`, `& cmd (file)`, `& ./deploy.sh a b`, `& /usr/bin/env x`,
  `& 7z a x.7z`, `& git log --format='%H %s'`, `& echo type true Error`, and a pipeline over several lines, each with its exact word
  list. Rejected, with a message containing the quoted text:

  | Source | Message contains |
  |---|---|
  | `ls -la`, `cd ..`, `./run.sh` | `commands in files start with '&'` |
  | `` & echo `date` `` | `(& date)?` |
  | `& echo ${HOME}`, `& echo $1`, `& echo $?` | `env "HOME"`, `args`, `only available at the prompt` |
  | `& diff <(a) b` | `only available at the prompt` |
  | `& echo $HOME` | `env "HOME"` |
  | `& echo $(date)` | `(& date)?` |
  | `& a && b`, `& a \|\| b`, `& a &` | `only available at the prompt` |
  | `if [ -f x ]; then` | `not available in files` |
  | `let passthrough f () = & vim` | `no longer needed` |
  | `& cat <<EOF` | `only available at the prompt` |

- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: FAIL.
  `git status` parses as a call whose node has `maybeCommand == true`; Task 10 decides.
- [ ] **Step 3: Implement.** Leave the lexer's F# mode **before** reading past `&`, and enter it again for `{…}` after `&` and for
  `(…)`. Today's `Parser::parseShellCommandExpr` reads past `&` first, which is why `& ./run.sh` fails today; do not copy that.
  Any token that has text counts as a word here, keywords included.
- [ ] **Step 4: Run test `test-endo-frontend`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): parse commands and reject prompt-only syntax`.

### Task 8: Strict test corpus

**Files:**
- Create: `tests-strict/**`, `tests-strict/README.md`, `src/frontend/syntax/Corpus_test.cpp`
- Modify: `.github/workflows/build.yml` (the `find` in "Check endo formatting")

- [ ] **Step 1: Write the failing test** `Corpus_test.cpp`: every `.endo` file below `tests-strict/` parses without
  diagnostics, unless it has an `# expect-error:` line. The folder comes from a compile definition `ENDO_STRICT_TESTS_DIR`.
- [ ] **Step 2: Convert** about 150 files, all by the rules of the spec's table "Which of today's features files keep":
  - from `tests/arithmetic`, `basics`, `match`, `patterns`, `records`, `recursion`, `ref`, `let-in`: every file in mode `execute`
    that uses neither commands nor `$`;
  - from `tests/functions`, `lambdas`, `lists`, `types`: at most 10 per folder, chosen so that each language feature in the folder
    appears once;
  - all of `examples/` and `data/completers/`, into `tests-strict/examples/` and `tests-strict/completers/`, the latter with
    `SshHosts.endo` as the spec describes.

  File names start with a lower-case letter, since others are modules. `# mode: check` replaces the old mode. `# expect:` lines
  are adjusted to the printing rules of `docs/internals/typed-tree.md`, so `4` for a float becomes `4.0`. A bare value becomes
  `println`. Accumulators get a `requires` or a `checked…` call. `README.md` lists what was left out, and why.
- [ ] **Step 3: Run test `test-endo-frontend`.** Expected: PASS after fixing parser bugs, each with a row in the test table of its
  parser task.
- [ ] **Step 4: Exclude** `./tests-strict/*` and `./src/runtime/library/*` from the CI formatting check; the formatter learns the strict
  syntax in plan 1.3. Run the workflow's command locally. Expected: exit 0.
- [ ] **Step 5: Commit** `test(strict): convert a first set of tests to the strict language`. **Part B ends here:** full `ctest`, then
  ask the owner about a pull request.

---

## Part C: the checker

### Task 9: Built-in catalogue

**Files:**
- Create: `src/runtime/library/{Natives.endoi,Prelude.endo,Seq.endo}`,
  `src/frontend/catalogue/{Catalogue.hpp,Catalogue.cpp,Catalogue_test.cpp}`,
  `cmake/EmbedFiles.cmake` (writes the library files into a generated `.cpp`)

**Interfaces:**
- Consumes: `syntax::parse`, `typedtree::Constraint`.
- Produces, in `endo::frontend`:

  ```cpp
  /// What a type variable is limited to; Integer and Number only occur in the catalogue.
  enum class TypeLimit : uint8_t { Comparable, Ordered, FunctionFree, Integer, Number };
  struct LibraryFile { std::string name; std::string content; };
  struct CatalogueFunction { std::string name; Scheme type; uint32_t arity; bool isNative; std::vector<typedtree::MarkKind> marks; };
  struct CatalogueType { std::string name; syntax::TypeDecl const* declaration; std::string closedBy; /* empty: not disposable */ };
  class Catalogue
  {
    public:
      [[nodiscard]] static std::expected<Catalogue, std::vector<Diagnostic>> load(std::span<LibraryFile const> files);
      [[nodiscard]] static Catalogue const& builtIn();     // the embedded files
      [[nodiscard]] CatalogueFunction const* findFunction(std::string_view name) const;
      [[nodiscard]] CatalogueType const* findType(std::string_view name) const;
  };
  ```

  `Scheme` (in `src/frontend/check/Scheme.hpp`, created here) is a type with numbered variables and a set of `TypeLimit` for each.

- [ ] **Step 1: Write the library files.** `Natives.endoi` has three kinds of lines:

  ```
  val checkedAdd<'n: integer> : 'n -> 'n -> option<'n>
  val shiftLeft<'n: integer> : 'n -> i64 -> 'n marks shiftAmount
  type FileHandle closed by File.close
  ```

  and ordinary `type` declarations such as `type Error = { code: i64; message: str }`. Signatures are today's, from
  `docs/language/standard-library.md`, with `i64` for `int`, `f64` for `float`. So `head`, `nth`, `last` and `reduce` return an `option`,
  and `tail []` is `[]`.

  | Where | Names |
  |---|---|
  | `Prelude.endo` | `length isEmpty head tail nth last replicate map filter fold reduce find exists forall each reverse distinct sortBy groupBy take drop zip flatten append range fst snd trd ignore not Option.map Option.bind Option.defaultValue` |
  | `Seq.endo` | `Seq.take Seq.toList Seq.each`, for sequences; today's `take`, `toList` and `each` accept both, which one signature cannot say |
  | Natives, output and system | `print println env Env.set which rand sleep time fetch httpServe exec exit`, and all of `File.` `Path.` `DateTime.` `Size.` `TimeSpan.` `Completion.` `Json.` as documented |
  | Natives, text | `concat format toText trim toLower toUpper contains startsWith endsWith replace split lines join bytes codepoints graphemes byte_length codepoint_length grapheme_length formatNumber formatDateTime formatMode formatTimeSpan markdown repeat parseI64 parseF64` |
  | Natives, numbers | `sum` (mark `overflow`) and `checkedSum` over `list<'n>`; `checked…`, `wrapping…`, `saturating…` for `Add Sub Mul Div Neg Pow` (`Div`: mark `divisionByZero` except for `checked`; `Pow`: `negativeExponent` except for `checked`); `shiftLeft shiftRight`; `tryI8`…`tryU64` |
  | Natives, other | `sort` (`ordered`), `ps`, `ls`, `isReadable isWritable isExecutable` |
  | Removed, with replacement | `int_of_string` → `parseI64`, `string_of_int` → `toText`, `string_length` → `grapheme_length`, `string` → `toText`, `toList` → `Seq.toList` |

  Conversions such as `u8 x`, `f64 x` and `bigint x`, and `ref`, `force`, `args` are part of the language, not of the catalogue.

- [ ] **Step 2: Write failing tests.** `findFunction("map")` has type `('a -> 'b) -> list<'a> -> list<'b>`, arity 2, not native;
  `checkedAdd` is native with limit `Integer`; `shiftLeft` has the mark `ShiftAmount`; `findType("FileHandle")` is closed by `File.close`.
  A duplicate name, an unknown mark and an unknown type in a signature are errors with file and line. Every user-facing name of today's
  `stdlibDescriptors()` is in the catalogue or in the "Removed" row (this test lives in `test-endo-language`, which may link both). Every
  name that is called but not defined in a file below `tests-strict/` is in the catalogue.
- [ ] **Step 3: Run tests `test-endo-frontend` and `test-endo-language`.** Expected: FAIL.
- [ ] **Step 4: Implement.** Functions in `.endo` library files must state all types; their bodies are checked from Task 11 on.
- [ ] **Step 5: Run both tests.** Expected: PASS.
- [ ] **Step 6: Commit** `feat(frontend): add the built-in catalogue`, then **gate:** ask `endo-isoline` to agree to the three library files, as in
  Task 1. Task 10 may start meanwhile.

### Task 10: File kinds, modules and names

**Files:**
- Create: `src/frontend/check/{FileKind.hpp,FileKind.cpp,Modules.hpp,Modules.cpp,Modules_test.cpp,Resolver.hpp,Resolver.cpp,Resolver_test.cpp}`

**Interfaces:**
- Consumes: `syntax::File`, `Catalogue`.
- Produces:

  ```cpp
  [[nodiscard]] typedtree::FileKind fileKindOf(std::filesystem::path const& path);

  struct LoadedModule { std::string name; std::filesystem::path path; std::string source; };
  struct ImportError { std::string message; std::vector<std::filesystem::path> searched; };
  class ModuleSource                                        // injected
  {
    public:
      virtual ~ModuleSource() = default;
      /// Looks next to `importer` first, then in the search paths. The file name must match exactly.
      [[nodiscard]] virtual std::expected<LoadedModule, ImportError> load(std::string_view moduleName,
                                                                         std::filesystem::path const& importer) = 0;
  };
  class FileModuleSource final: public ModuleSource
  {
    public:
      FileModuleSource(core::platform::FileSystem const& fs, std::vector<std::filesystem::path> searchPaths);
  };

  using Target = std::variant<LocalRef, TopLevelRef, ImportRef, BuiltinRef>;
  struct ResolvedFile
  {
      syntax::File file;
      typedtree::FileKind kind;
      std::unordered_map<syntax::NodeId, Target> targets;      // every name in expressions, patterns and types
      std::vector<std::string> imports;                        // in the order in which they initialise
  };
  [[nodiscard]] ResolvedFile resolve(syntax::File file, typedtree::FileKind kind, Catalogue const& catalogue,
                                     ModuleExports const& imported, Diagnostics& diagnostics);
  ```

  `ModuleExports` maps a module name to its exported names, types and, from Task 11 on, their schemes. Nodes of the syntax tree get a
  `NodeId` when created (add it in `Syntax.hpp`).

- [ ] **Step 1: Write failing tests.**
  - `fileKindOf`: `SshHosts.endo` Module; `init.endo`, `.local-env.endo`, `completers/ssh.endo` Session; `deploy.endo` and `deploy` Script;
    `completers/SshHosts.endo` Module.
  - Errors: unknown name with the closest known name as hint; `n-a` with the hint `write n - a`; `git status` with `commands in files start
    with '&'`; importing a script (`'deploy' is a script and cannot be imported`); a private member; a circular import naming the whole
    chain; a missing module naming every searched path; `import Sshhosts` with `SshHosts.endo` present, on a file system that ignores case;
    two opened modules with the same name used bare; a removed built-in with its replacement.
  - A file's own `map` hides the built-in, without a warning.
  - A misspelt name used 20 times gives one error that says `used 20 times`.
- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: FAIL.
- [ ] **Step 3: Implement.** Compare names with the real directory listing to enforce case. The tests need an in-memory `FileSystem` that ignores
  case; put it into `src/frontend/check/CaseInsensitiveFileSystem_testing.hpp`.
- [ ] **Step 4: Run test `test-endo-frontend`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): resolve names, modules and file kinds`.

### Task 11: Plain type inference

**Files:**
- Create: `src/frontend/check/{Inference.hpp,Inference.cpp,Inference_test.cpp}`

**Interfaces:**
- Consumes: `ResolvedFile`, `Catalogue`, `ModuleExports`, `Scheme`, `typedtree::TypeTable`.
- Produces:

  ```cpp
  struct TypedFile
  {
      ResolvedFile resolved;
      typedtree::TypeTable types;
      std::unordered_map<syntax::NodeId, typedtree::TypeId> typeOf;                      // every expression and pattern
      std::unordered_map<syntax::NodeId, std::vector<typedtree::TypeId>> typeArguments;  // every use of a generic function
      std::unordered_map<std::string, Scheme> exports;
  };
  [[nodiscard]] TypedFile infer(ResolvedFile file, Catalogue const& catalogue, ModuleExports const& imported,
                                Diagnostics& diagnostics);
  ```

- [ ] **Step 1: Write failing tests**, one table for inferred types:

  | Source | Type of the last binding |
  |---|---|
  | `let x = 42` | `i64` |
  | `let x: u8 = 42` | `u8` |
  | `let f (x: u8) = x + 5` | `u8 -> u8` |
  | `let add x y = x + y` | `i64 -> i64 -> i64` |
  | `let id x = x` | `'a -> 'a` |
  | `let same a b = a == b` | `'a -> 'a -> bool` with `'a: comparable` |
  | `let mk x = ref x` | `'a -> ref<'a>` with `'a: function-free` |
  | `let greet name = "Hi " + name` | `str -> str` |
  | `let compose f g x = g (f x)` | `('a -> 'b) -> ('b -> 'c) -> 'a -> 'c` |
  | `let add5 = (fun x y -> x + y) 5` | `i64 -> i64` |
  | `let y = -9223372036854775808` | `i64` |
  | `let xs = [Some 1; None]` | `list<option<i64>>` |
  | `type P = { x: i64; y: i64 }`, `let sumP p = p.x + p.y` | `P -> i64` |
  | `let big = ps () \|> filter (_.pid > 10)` | `list<ProcessInfo>` |
  | `let q (s: str) = (let n = (parseI64 s)? in Ok (n + 1))` | `str -> result<i64, str>` |
  | `let safe (r: result<i64, str>) = try r with \| Error _ -> 0` | `result<i64, str> -> i64` |
  | `import Math` with `let square (x: i64): i64 = x * x`, then `let y = Math.square 3` | `i64` |

  and one for errors, checking message text and line:

  | Source | Message contains |
  |---|---|
  | `let x: u8 = 300` | `300 does not fit in u8` |
  | `let x = 9223372036854775808` | `does not fit in i64` |
  | `let x: int = 1`, `let y: float = 1.0` | `use i64`, `use f64` |
  | `let y: f64 = 1` | `write 1.0` |
  | `let x = 5` then `let f (b: u8) = b` then `f x` | `expected u8, got i64` |
  | `1 + 1.0` | `convert one side` |
  | `"=" * 40` | `use repeat 40 "="` |
  | `if 1 then 2 else 3` | `expected bool, got i64` |
  | `if c then 1 else "a"` | `branches have different types` |
  | `let f x = x?` | `write Ok or Some` |
  | `let r = ref []`, `r <- [1]`, then `r.value` used as `list<str>` | `expected list<str>, got list<i64>` |
  | `let same a b = a == b` then `same same same` | `cannot be compared` |
  | `mk (fun y -> y)` with `mk` from above | `cannot hold a function` |
  | `let f p = p.x` with two records that have `x` | `add a type annotation` |
  | `let f () = 1` then `f` as a statement | `write 'f ()' to call it` |
  | `let f x = x x` | `would contain itself` |
  | a wrong type in one function and another in the next | exactly two errors |

  `Prelude.endo` and `Seq.endo` check without errors, and each function infers the type it states.
- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: FAIL.
- [ ] **Step 3: Implement** Hindley-Milner with union-find, one declaration group at a time, limits joined when variables unify. Pass an
  expected type down where there is one; literals take it. The left side of `|>` is inferred before the right. After each group, number
  variables that are still open become `i64` or `f64`. Only functions and literals are generalised. An expression with an error gets a type that
  fits everywhere, so that it causes no further errors. Properties (`.fst`, `.0`, `.isSome`, `.length`, …) come from one table, then record fields
  by the spec's rule, then a function `name` whose first parameter fits. A named type with `where` counts as its base type; `Port x` and `tryPort x`
  convert from the base. `?` at a script's top level is allowed and ends the script on `Error` or `None`. Commands have the types stated in the
  spec under "Printing or capturing".
- [ ] **Step 4: Run test `test-endo-frontend`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): infer plain types`.

### Task 12: Exhaustiveness and the other strict rules

**Files:**
- Create: `src/frontend/check/{Exhaustiveness.hpp,Exhaustiveness.cpp,Exhaustiveness_test.cpp,Rules.hpp,Rules.cpp,Rules_test.cpp}`

**Interfaces:**
- Consumes: `TypedFile`.
- Produces: `void checkExhaustiveness(TypedFile const&, Diagnostics&)`, `void checkRules(TypedFile const&, Catalogue const&, Diagnostics&)`.

- [ ] **Step 1: Write failing tests.** Exhaustiveness, with the missing pattern in the message:

  | Match on | Arms | Expected |
  |---|---|---|
  | `option<i64>` | `Some x` | `missing: None` |
  | `list<i64>` | `[]`, `[x]` | `missing: _ :: _ :: _` |
  | `(bool, bool)` | `(true, _)`, `(_, true)` | `missing: (false, false)` |
  | `i64` | `0`, `1` | `missing: any other value` |
  | `Shape` | `Circle r when r > 0.0`, `Point` | `missing: Circle _` |
  | `try … with` on `result<i64, str>` | `Error "a"` | `missing: Error _` |
  | `bool` | `true`, `false`, `_` | warning `never reached` on `_` |

  Rules, all errors:

  | Source | Message contains |
  |---|---|
  | `let (Some x) = o` | `use 'match'` |
  | an unused `result` as a statement, except a command | `result is not used` |
  | any other unused value that is not `unit` | `value is not used` |
  | a lambda or nested function using an outer `let mut` | `use a 'ref'` |
  | a `ref`, or a top-level `let mut`, of a function or of a record with a function field | `cannot hold a function` |
  | `type Knot = \| Knot of (Knot -> i64)`, also through a second or a generic type | `refers to itself in a function's argument` |
  | `f == g`, `[ref 1] == [ref 2]`, `true < false` | `cannot be compared` |
  | `shape.radius` where one case lacks it | `not every case` |
  | a disposable bound with plain `let` | `let use` |
  | `exit 1` inside a function, or in a session file | `only allowed at the top level of a script` |
  | an exported module function without parameter or result types | `spell out` |
  | `yield` in a lambda inside `seq` | `not inside a lambda` |

- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: FAIL.
- [ ] **Step 3: Implement** exhaustiveness with Maranget's usefulness algorithm ("Warnings for pattern matching", 2007),
  which also yields the missing pattern and unreachable arms. Guarded arms do not count as covering. Limit the work per
  `match` to 100,000 steps and report `too complex to check` as an error beyond that.
- [ ] **Step 4: Run test `test-endo-frontend`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): check exhaustiveness and strict rules`.

### Task 13: Lowering to the typed tree

**Files:**
- Create: `src/frontend/check/{Lowering.hpp,Lowering.cpp,Lowering_test.cpp,Checker.hpp,Checker.cpp,Checker_test.cpp}`

**Interfaces:**
- Consumes: `TypedFile`, `typedtree::{Tree, requiredMarks, validate, toText}`, `ModuleSource`.
- Produces:

  ```cpp
  struct NotChecked { SourceRange range; std::string what; };  // "uses", "requires", "where", "command", "module top level"
  struct CheckResult
  {
      std::string file;
      std::optional<typedtree::Tree> tree;     // absent after an error, or if the file uses a command
      std::vector<Diagnostic> diagnostics;
      std::vector<NotChecked> notChecked;
      std::vector<SourceRange> manualResources;                // every `let manual`
  };
  class Checker                                                // keeps checked modules, so each is checked once
  {
    public:
      Checker(Catalogue const& catalogue, ModuleSource& modules);
      /// The result for the file, followed by those of modules it imports that were not reported before.
      [[nodiscard]] std::vector<CheckResult> check(std::string source, std::filesystem::path const& path);
  };
  ```

- [ ] **Step 1: Write failing tests** that compare `toText` with expected text:
  - `inc`, `shapes`, `loops` and `cleanup`: compiling `src/typedtree/testdata/*.endo` gives exactly the `.tree` file next to it.
  - Signed `a / b` has marks `divisionByZero` and `overflow`; on `u8` and for `%` only `divisionByZero`; on `f64`
    none. `xs[i]` has `index`; `u8 x` with `x: i64` has `narrowing`; `i64 x` with `x: u8` has none; `x ** y` has
    `negativeExponent` and `overflow`; `shiftLeft x n` has `shiftAmount`; `unreachable` has its own.
  - `map (add 1) xs` has a `partial`; `let h x = fun y -> x + y` has one parameter and a lambda capturing `x`;
    `h 1 2` is `callIndirect` around `callDirect`; `apply add 1` with `let apply f x = f x` is a `callIndirect` with one
    argument; a recursive function inside a function gives `letRec`.
  - `let rec loop n = if n == 0 then 0 else loop (n - 1)` marks the call as `tail`; the same call inside a scope with
    `let use`, or in a `try` body, does not.
  - `println "a"`, `let x = readLine ()`, `println x` give `initTopLevel` between the two calls.
  - `x?` in a function becomes a `match` with `exitWith function`, inside `try … with` with that `tryWith`'s number; a comprehension becomes
    calls of `map` and `filter`; `|>`, `>>`, `_`, `?.` and `?|` leave no trace.
  - A list literal with 10,000 elements gives one `list` node.
  - A function with `requires` gives a tree, one `NotChecked` entry, and `requires` in that function's `notChecked`; a file with `& git status`
    gives no tree, no error, and an entry `command`; a module with anything but definitions at its top level gives an entry `module top level`.
  - An error in an imported module is reported once, in the result with that module's file name, when two files import it.
  - Every tree from every file in `tests-strict/` without `# expect-error:` passes `validate` and survives `fromText(toText(tree))`.
- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: FAIL.
- [ ] **Step 3: Implement.** Marks come from `requiredMarks` (Task 2) and nowhere else. `Checker::check` runs parse,
  resolve, infer, exhaustiveness, rules and lower, stops before lowering if there are errors, and in debug builds validates the result.
- [ ] **Step 4: Run test `test-endo-frontend`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): lower checked files to the typed tree`.

### Task 14: `endo check`

**Files:**
- Create: `src/shell/{CheckCommand.hpp,CheckCommand.cpp,CheckCommand_test.cpp}`
- Modify: `src/shell/main.cpp` (dispatch next to `format`), `src/shell/CMakeLists.txt`, `src/shell/HelpPrinter.cpp`

**Interfaces:**
- Consumes: `Checker`, `FileModuleSource`, `formatDiagnostic`.
- Produces: `int runCheckCommand(std::span<char const* const> args, core::platform::FileSystem const& fs, std::ostream& out,
  std::ostream& err)` in `endo::check`.

  | Option | Effect |
  |---|---|
  | `FILE…` or a folder | checks each file, or every `.endo` file below the folder |
  | `--module-path=DIR` | adds a search path, like the option of `endo` itself |
  | `--json` | one JSON object with `files`, each with `diagnostics`, `notChecked`, `manual` and `duties` |
  | `--tree` | prints the typed tree's text form; exactly one file |

  Exit status: 0 without errors, 1 with errors, 2 for wrong usage or an unreadable file. `--forbid`, `--fresh` and
  `--signatures` belong to later plans and are unknown options for now.

- [ ] **Step 1: Write failing tests.** A correct file with two signed divisions, one `requires` and one `let manual` exits 0 and its output ends
  with exactly the following; duties in library functions do not count:

  ```
  ok: 1 file, no errors
  not verified: 4 places still need a proof
  not checked yet: 1 clause
  manual resources: 1
  ```

  Further: a type error exits 1 and prints the format of Task 4; `--json` output parses and has the same counts; a
  missing file exits 2 and names it; a folder checks files in sorted order.
- [ ] **Step 2: Run test `test-endo-shell`.** Expected: FAIL.
- [ ] **Step 3: Implement.** The existing `--check` flag stays as it is.
- [ ] **Step 4: Run test `test-endo-shell`,** then `build/clang-debug/src/shell/endo check src/runtime/library/Prelude.endo` and the same for
  `tests-strict/examples`. Expected: PASS, and exit 0 twice.
- [ ] **Step 5: Commit** `feat(shell): add endo check`.

### Task 15: Check mode in endo-test

**Files:**
- Create: `tests-strict/meta/{passes,fails,marks}.endo`
- Modify: `src/endo-test/{TestFileParser.hpp,TestFileParser.cpp,TestExecutor.cpp,CMakeLists.txt}`, `AGENT.md` (directive tables)

**Interfaces:**
- Consumes: `Checker`.
- Produces: `TestMode::Check` for `# mode: check`. Without `# expect-error:` the file must check without errors. With it, the check must fail and
  every given text must appear. `# expect:` lines are ignored in this mode and kept for the port. `# expect-marks: overflow divisionByZero`
  compares the kinds of all marks in order.

- [ ] **Step 1: Write the three sample files** and register
  `add_test(NAME endo-test-strict COMMAND endo-test --dir "${CMAKE_SOURCE_DIR}/tests-strict")`.
- [ ] **Step 2: Build target `endo-test`, then run** `ctest --preset clang-debug -R '^endo-test-strict$' --output-on-failure`. Expected: FAIL,
  unknown mode.
- [ ] **Step 3: Implement.** Pass the whole file to the checker, header included, so that line numbers are right.
- [ ] **Step 4: Run it again.** Expected: PASS for all of `tests-strict/`. A file that reveals a checker bug gets a fix in the owning component
  and a unit test there, not a workaround in the file.
- [ ] **Step 5: Commit** `test(strict): run the strict tests with endo-test`.

### Task 16: Documentation and final check

**Files:**
- Create: `docs/language/strict/{index.md,types.md,files.md}`
- Modify: `mkdocs.yml`, `AGENT.md` (component map), `ROADMAP-Language.md`, `ROADMAP.md`

- [ ] **Step 1: Write the pages.** `index.md` says what the strict language is, that it can be checked but not run yet, and shows
  `endo check` with one real error. `types.md` covers number types, literals, conversions, comparison and exhaustive `match`; `files.md` covers file
  kinds, visibility and the "Which of today's features files keep" table. Every `endo` block has `<!-- endo-no-check -->`. Copy each example into a
  file under `tests-strict/docs/`, so that it is checked.
- [ ] **Step 2: Update** the component map in `AGENT.md` with both libraries and `src/runtime/library/`, and the status in both roadmaps.
- [ ] **Step 3: Run everything:** `ctest --preset clang-debug`, and the same with preset `clang-debug-agent`. Expected: the baseline from Setup plus
  the new tests, and unchanged results of `endo-test` and `endo-examples`.
- [ ] **Step 4: Commit** `docs: document the strict language and endo check`. **Part C ends here.** Tell `endo-isoline`.

## Left for later plans

- 1.2: what captured output that is not valid UTF-8 becomes; `uses` and effects, checking commands and modules' top-level code, local `ref` rules for `state`, `.endoi`
  generation, effects in the catalogue.
- 1.3: contracts, conditions, value parameters, lemmas, measures, their marks, the formatter, `--forbid`.
- Switch: running strict files, the prompt, LSP, converting all tests, removing `--check`.
