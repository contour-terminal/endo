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

**Setup.** Work in a new worktree on branch `feature/strict-front-end`, created from
`docs/strict-verified-language-design`; the main checkout holds stale `src/{crispy,coro,net}` folders that
stop CMake. Rebase onto `master` once the core-cpp update (endo#205) is merged. On this Mac:

```bash
export PATH=/opt/homebrew/opt/llvm@23/bin:$PATH
cmake --preset clang-debug -DENABLE_CLANG_TIDY=OFF
```

"Run test X" below means:
`cmake --build --preset clang-debug --target X && ctest --preset clang-debug -R '^X$' --output-on-failure`.

## Review Focus

1. **Line endings and invisible characters**: a file with CRLF line endings, a UTF-8 byte order mark or tab
   indentation. CRLF and the mark must parse like a plain file; a tab in indentation must give one clear error.
   Task 5.
2. **Very deep nesting**, as generated code can have: 10,000 open parentheses must give an error, not a stack
   overflow. Task 5.
3. **The smallest `i64`**: `-9223372036854775808` is valid, `9223372036854775808` is not, and `n-1`, `n - 1`
   and `f -1` must mean subtraction, subtraction and a call. Tasks 5 and 9.
4. **One mistake, one error**: a misspelt name used twenty times must not bury the cause, and a syntax error in
   one function must not hide type errors in the next. Tasks 5 and 9.
5. **Imports on macOS and Windows**: `import sshHosts` must not find `SshHosts.endo` just because the file
   system ignores case; a missing or circular import names the files involved. Task 8.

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
| `src/frontend/check/FileKind.*`, `Resolver.*`, `Inference.*`, `Exhaustiveness.*`, `Rules.*`, `Lowering.*`, `Checker.*` | The checker, one step per file |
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
  result, curried), `list`, `option`, `result`, tuple, `ref`, `lazy`, `seq`, named type with arguments.
  Named types are records or unions declared in a file. Plan 1.3 adds conditions and value parameters.

  **Names** are one of: local (number unique in its function), top-level binding (number unique in the file),
  import (module name and binding name), built-in (catalogue name). A top-level binding is immutable or
  mutable, and has `outlivesCommand`, which is false in every file and used by the prompt later.

  **Calls**

  | Node | Meaning |
  |---|---|
  | `callDirect` | known function, exactly as many arguments as its definition has parameters, type arguments listed |
  | `partial` | known function, fewer arguments; runs nothing |
  | `callIndirect` | function value and its arguments, one or more; generated code compares counts. Applying the result of a call to further arguments is this node around `callDirect` |

  `callDirect` and `callIndirect` carry `tail`. A call inside a scope that still has cleanup to run is never a
  tail call. A function definition or lambda has its parameter count as written, and lists its captured locals.
  `let h x = fun y -> …` has one parameter.

  **Expressions** (besides calls): `int`, `float`, `string`, `bool`, `unit`, `local`, `topLevel`, `import`,
  `builtin`, `lambda`, `arith`, `negate`, `compare`, `and`, `or`, `not`, `convert`, `index`, `block`, `let`,
  `assign`, `newRef`, `readRef`, `writeRef`, `if`, `match`, `while`, `forList`, `forRange`, `forSeq`, `break`,
  `continue`, `tuple`, `record`, `updateRecord`, `case`, `field`, `lazy`, `seq`, `yield`, `yieldAll`,
  `tryWith`, `tryFinally`, `exitWith`, `unreachable`. `case` builds union cases, `Some`, `None`, `Ok`,
  `Error`, `::` and `[]`. `exitWith` is what `?` becomes: it leaves the enclosing function, or the nearest
  `tryWith` body, with an `Error` or `None`, through all cleanup in between. `block` lists the locals to close
  at its end, in order.

  **Marks:** `overflow`, `divisionByZero`, `index`, `narrowing`, `shiftAmount`, `negativeExponent`,
  `unreachable`. Numbered from 0 in source order, unique per file. Table states: `open`, `proven`,
  `keepCheck`. A `/` has the marks `divisionByZero` and `overflow`; `%` has only `divisionByZero`. `convert`
  has a mark only if it narrows.

  **Meaning:** operands and arguments are evaluated left to right, the function before its arguments; `and` and
  `or` stop early; integer arithmetic without a failing mark is exact; `/` rounds toward zero; `%` takes the
  sign of the left operand; `match` tries arms in order; records evaluate fields as written. Printing: integers in
  decimal, floats in the shortest form that reads back equal and always with a `.` or exponent, `true`/`false`,
  strings unquoted at the top and quoted inside other values, lists as `[1; 2]`, tuples as `(1, 2)`, records as
  `{ name = "a"; age = 1 }`, cases as `Some 1`, `Circle 5.0`.

  **Changing this document:** a pull request of its own, agreed by both sessions, that raises the version
  number in the text form.

- [ ] **Step 2: Add the golden example.** The text form of `let inc x = x + 1` followed by `println (inc 41)`
  in `inc.endo`, verbatim in the document and in `src/typedtree/testdata/inc.tree`:

  ```
  (tree 1 "inc.endo" script
    (types
      (0 i64)
      (1 (fun 0 0))
      (2 unit))
    (function 0 "inc" 1 (generics 0) (params (0 "x" 0)) (captures)
      (arith add 0 @1:13-1:18 (marks (0 overflow))
        (local 0 0 @1:13-1:14)
        (int 1 0 @1:17-1:18)))
    (main
      (callDirect (builtin "println") 2 @2:1-2:17 (typeArgs 0)
        (callDirect (topLevel 0) 0 @2:10-2:16 (typeArgs)
          (int 41 0 @2:14-2:16)))))
  ```

  Rules to state: every expression is `(kind payload type @range children…)`; `tail` follows the range where it
  applies; lines and columns start at 1 and the end column is one past the last character; strings use the
  escapes `\n \t \r \" \\ \u{…}`; `;` starts a comment.

- [ ] **Step 3: Check** that `python3 scripts/check-doc-snippets.py docs/internals/typed-tree.md` finds no
  `endo` block to run. Commit: `docs: define the typed tree interface`.

- [ ] **Step 4: Gate.** Send the document to the `endo-isoline` session and ask for agreement or changes. Record
  the agreed changes in the document and commit. **Do not start Task 2 before it agrees.** Where the agreed
  document differs from this plan, the document wins.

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

  class Tree                                                  // owns everything, movable, not copyable
  {
    public:
      Tree(std::string fileName, FileKind kind);
      ExprId addExpr(Expr expr);
      MarkId addMark(Mark mark);
      BindingId addBinding(Binding binding);
      TypeDeclId addTypeDecl(TypeDecl decl);
      // const accessors: types(), expr(id), mark(id), marks(), bindings(), typeDecls(), main(), fileName(), kind()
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

- [ ] **Step 2: Run test `test-endo-typedtree`.** Expected: does not build, `Tree.hpp` missing.
- [ ] **Step 3: Implement.** Targets `endo-typedtree` (static, links `core::base` only) and
  `test-endo-typedtree`. The validator walks from `main` and every binding with an explicit stack, so deep trees
  cannot overflow the C++ stack. Which marks a node must have comes from one table keyed by node, operator and type
  class; Task 11 uses the same table through
  `std::span<MarkKind const> requiredMarks(Expr const& expr, TypeTable const& types)`.
- [ ] **Step 4: Run test `test-endo-typedtree`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(typedtree): add the typed tree and its validator`.

### Task 3: Text form

**Files:**
- Create: `src/typedtree/{Text.hpp,Text.cpp,Text_test.cpp}`, `src/typedtree/testdata/{inc,shapes,loops,cleanup}.tree`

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
    `exitWith` and `unreachable`.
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
  // Lexer.hpp: which mode the first token is read in. Default keeps today's behaviour.
  enum class LexerStart : uint8_t { Shell, FSharp };
  explicit Lexer(std::unique_ptr<Source> source, bool collectComments = false, LexerStart start = LexerStart::Shell);

  namespace endo::frontend {
  using typedtree::SourceRange;
  enum class Severity : uint8_t { Error, Warning, Note };
  struct Diagnostic { Severity severity; std::string message; std::string file; SourceRange range; std::string hint; };
  class Diagnostics            // collects, keeps order
  {
    public:
      void error(SourceRange range, std::string message, std::string hint = {});
      void warning(SourceRange range, std::string message, std::string hint = {});
      void note(SourceRange range, std::string message);
      [[nodiscard]] bool hasErrors() const noexcept;
      [[nodiscard]] std::span<Diagnostic const> all() const noexcept;
  };
  /// The layout shown in the spec: message, source line, caret line, optional `fix:` line.
  [[nodiscard]] std::string format(Diagnostic const& diagnostic, std::string_view source);
  }
  ```

- [ ] **Step 1: Write failing tests.** `Lexer("a + b", false, LexerStart::FSharp)` gives `Identifier Plus
  Identifier`. `format` for an error at 1:9-1:10 in `let x = y` with hint `define y` gives exactly:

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

  Layout tests: a function body, `if`/`else`, `match` arms, `while … do` and `for … do` bodies by indentation; a
  pipeline continued with a leading `|>`; a closing `)` on its own line; nested functions.

  Error tests, checking message and line:

  | Source | Message contains |
  |---|---|
  | `"Hello, $name"` | `use $"Hello, {name}"` |
  | `return 1` | `'return' is not available in files` |
  | `"=" * 40` | parses; rejected in Task 9 |
  | a tab in indentation | `use spaces for indentation`, once per file |
  | 10,000 × `(` | `nested too deeply` |
  | a broken function followed by a correct one | one error, and the second function is in the result |

  The same small program with CRLF line endings, and with a byte order mark, prints the same as without.
- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: FAIL.
- [ ] **Step 3: Implement** with precedence climbing over one operator table taken from
  `docs/language/operators-and-pipelines.md` section 8.9, with `>>` and `<<` between `|>` and `||`. Blocks compare
  token columns with the column of the first token in the block. The lexer returns `-1` as one `Number`; after an
  operand it means subtraction unless there is a space before and none after it. Nesting limit: 256. After an error,
  skip to the next token at column 1.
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

- [ ] **Step 1: Write failing tests.** Every `endo` block of the spec parses without diagnostics; `…` in them is
  replaced by `unreachable`. Tests check the clause lists of `clampIndex`, `average`, `lengthAppend` and `gcd`, and
  the types of `at`, `zipSame`, `Vec` and `Port`. Patterns: every form in `docs/language/pattern-matching.md` that has a
  test under `tests/patterns/` or `tests/match/`. Function types: `(f: (i: i64 where i >= 0) -> str uses net)`.
  `let requires = 1` and `let result = 2` still parse, because the words are reserved only in their positions.
  Errors: `let global x = 1`, `export X`, clauses in the wrong order (`'uses' must come before 'requires'`),
  `type Port = i64` without `where` (`an alias needs a condition`).
- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run test `test-endo-frontend`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): parse strict declarations, types and clauses`.

### Task 7: Commands, and prompt syntax that files reject

**Files:**
- Create: `src/frontend/syntax/{ParserCommand.cpp,ParserCommand_test.cpp}`

**Interfaces:**
- Produces: `CommandExpr { std::vector<EnvBinding> env; std::vector<Stage> stages; }`, where a `Stage` is either a
  command word list with redirects or a function expression, and records whether the name was quoted or a path.

- [ ] **Step 1: Write failing tests.** Accepted: all command examples in the spec's section "Files and the prompt",
  plus `& cmd > out.txt 2>&1`, `& { A = "1" } cmd`, `& cmd ...args`, `& cmd (file)`, and a pipeline over several
  lines. Rejected, with a message containing the quoted text:

  | Source | Message contains |
  |---|---|
  | `git status` | `commands in files start with '&'` |
  | `& echo $HOME` | `env "HOME"` |
  | `& echo $(date)` | `(& date)?` |
  | `& a && b`, `& a \|\| b`, `& a &` | `only available at the prompt` |
  | `if [ -f x ]; then` | `not available in files` |
  | `let passthrough f () = & vim` | `no longer needed` |
  | `& cat <<EOF` | `only available at the prompt` |

- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: FAIL.
- [ ] **Step 3: Implement.** Inside `&`, leave the lexer's F# mode as `Parser.cpp` does for `ShellCommandExpr` today;
  enter it again for `(…)`. Two bare words in a row where the first is not a known name cannot be told from a call
  here; the parser marks them and the resolver (Task 8) reports the command error.
- [ ] **Step 4: Run test `test-endo-frontend`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): parse commands and reject prompt-only syntax`. **Part B ends here:** full
  `ctest`, then ask the owner about a pull request.

---

## Part C: the checker

### Task 8: Catalogue, file kinds, names and imports

**Files:**
- Create: `src/runtime/library/{Natives.endoi,Prelude.endo,Seq.endo}`,
  `src/frontend/catalogue/{Catalogue.hpp,Catalogue.cpp,Catalogue_test.cpp}`,
  `src/frontend/check/{FileKind.hpp,FileKind.cpp,Resolver.hpp,Resolver.cpp,Resolver_test.cpp}`,
  `cmake/EmbedFiles.cmake` (writes the library files into a generated `.cpp`)

**Interfaces:**
- Produces, in `endo::frontend`:

  ```cpp
  enum class TypeClass : uint8_t { Any, Integer, Number };
  struct CatalogueEntry { std::string name; TypeSchemePtr type; bool isNative; SourceRange declaredAt; };
  class Catalogue
  {
    public:
      [[nodiscard]] static std::expected<Catalogue, std::vector<Diagnostic>> load(std::span<LibraryFile const> files);
      [[nodiscard]] static Catalogue const& builtIn();     // the embedded files
      [[nodiscard]] CatalogueEntry const* find(std::string_view name) const;
      [[nodiscard]] std::span<CatalogueEntry const> entries() const noexcept;
  };

  [[nodiscard]] typedtree::FileKind fileKindOf(std::filesystem::path const& path);

  class ModuleSource                                        // injected; the real one uses core::platform::FileSystem
  {
    public:
      virtual ~ModuleSource() = default;
      /// Looks next to `importer` first, then in the search paths. The file name must match exactly.
      [[nodiscard]] virtual std::expected<LoadedModule, ImportError> load(std::string_view moduleName,
                                                                         std::filesystem::path const& importer) = 0;
  };
  ```

  `Resolver` gives every name in a `syntax::File` its target: local, top-level, import or built-in.

- [ ] **Step 1: Write the library files.** `Natives.endoi` uses `val name : type`, and
  `val checkedAdd<'n: integer> : 'n -> 'n -> option<'n>` for functions over number types. It lists
  - from `StdlibDescriptors.cpp`: every function with a user-facing name that touches text, files, time or the
    system, with `i64` for `int`, plus the module functions (`File.`, `Path.`, `DateTime.`, `Size.`, `TimeSpan.`,
    `Completion.`);
  - new: `checkedAdd/Sub/Mul/Div/Neg/Pow`, `wrapping…` and `saturating…` of the same, `shiftLeft`, `shiftRight`
    (`'n -> i64 -> 'n`), one conversion `i8`…`f64`, `bigint` per type and `tryI8`…`tryU64`, `repeat : str -> i64 -> str`,
    `parseI64 : str -> result<i64, str>` and `parseF64` (for today's `int_of_string`), `sort`, `env : str -> option<str>`, `exec : str -> list<str> -> result<str, Error>`.

  `Prelude.endo` defines, by simple recursion: `length isEmpty head tail nth last replicate map filter fold reduce find
  exists forall each reverse take drop zip flatten checkedSum sum`. `head`, `tail` and `reduce` use `unreachable` for the
  empty list. `Seq.endo` defines `Seq.take`, `Seq.toList`, `Seq.each`: today's `take`, `toList` and `each` accept lists and
  sequences alike, which one signature cannot say.

- [ ] **Step 2: Write failing tests.**
  - `Catalogue::builtIn().find("map")` has type `('a -> 'b) -> list<'a> -> list<'b>` and `isNative == false`;
    `find("checkedAdd")` is native with class `Integer`. Two entries with one name are an error.
  - Every user-facing name in today's `stdlibDescriptors()` is in the catalogue or in a list of intended removals in the
    test: `int_of_string`, `string_of_int`, `string_length` and `not`, each with its replacement. `take`, `toList` and
    `each` count as present.
  - `fileKindOf`: `SshHosts.endo` Module; `init.endo`, `.local-env.endo`, `completers/ssh.endo` Session; `deploy.endo`
    and `deploy` Script; `completers/SshHosts.endo` Module.
  - Resolver errors: unknown name with the closest known name as hint; `git status` gives the command message of Task 7;
    importing a script (`'deploy' is a script and cannot be imported`); a private member; a circular import naming the
    whole chain; a missing module naming every searched path; `SshHosts.endo` found through `import Sshhosts` on a file
    system that ignores case is an error; two opened modules with the same name used bare; a name defined only at the
    prompt is simply unknown.
  - A misspelt name used 20 times gives one error that says `used 20 times`.
- [ ] **Step 3: Run test `test-endo-frontend`.** Expected: FAIL.
- [ ] **Step 4: Implement.** Bodies in `Prelude.endo` are type-checked from Task 9 on. Tell `endo-isoline` that these
  files exist, since it owns fast versions.
- [ ] **Step 5: Run test `test-endo-frontend`.** Expected: PASS.
- [ ] **Step 6: Commit** `feat(frontend): add the built-in catalogue and name resolution`.

### Task 9: Plain type inference

**Files:**
- Create: `src/frontend/check/{Inference.hpp,Inference.cpp,Inference_test.cpp}`

**Interfaces:**
- Consumes: resolved `syntax::File`, `Catalogue`, `typedtree::TypeTable`.
- Produces:

  ```cpp
  struct TypedFile { /* syntax file, resolved names, type of every expression, type arguments of every call */ };
  [[nodiscard]] TypedFile infer(ResolvedFile file, Catalogue const& catalogue, Diagnostics& diagnostics);
  [[nodiscard]] std::string typeToString(TypedFile const& file, std::string_view topLevelName);   // for tests
  ```

- [ ] **Step 1: Write failing tests**, one table for inferred types:

  | Source | Type of the last binding |
  |---|---|
  | `let x = 42` | `i64` |
  | `let x: u8 = 42` | `u8` |
  | `let f (x: u8) = x + 5` | `u8 -> u8` |
  | `let add x y = x + y` | `i64 -> i64 -> i64` |
  | `let id x = x` | `'a -> 'a` |
  | `let greet name = "Hi " + name` | `str -> str` |
  | `let compose f g x = g (f x)` | `('a -> 'b) -> ('b -> 'c) -> 'a -> 'c` |
  | `let add5 = (fun x y -> x + y) 5` | `i64 -> i64` |
  | `let y = -9223372036854775808` | `i64` |
  | `let xs = [Some 1; None]` | `list<option<i64>>` |
  | `let q (s: str) = let n = (parseI64 s)? in Ok (n + 1)` | `str -> result<i64, str>` |

  and one for errors, checking message text and line:

  | Source | Message contains |
  |---|---|
  | `let x: u8 = 300` | `300 does not fit in u8` |
  | `let x = 9223372036854775808` | `does not fit in i64` |
  | `let x: int = 1` | `use i64` |
  | `let y: float = 1.0` | `use f64` |
  | `let x = 5` then `let f (b: u8) = b` then `f x` | `expected u8, got i64` |
  | `1 + 1.0` | `convert one side` |
  | `"=" * 40` | `use repeat "=" 40` |
  | `if 1 then 2 else 3` | `expected bool, got i64` |
  | `if c then 1 else "a"` | `branches have different types` |
  | `let r = ref []`, `r <- [1]`, then `r.value` used as `list<str>` | `expected list<str>, got list<i64>` |
  | `let f () = 1` then `f` as a statement | `write 'f ()' to call it` |
  | `let f x = x x` | `would contain itself` |
  | a wrong type in one function and another in the next | exactly two errors |

  `Prelude.endo` and `Seq.endo` infer the types that their signatures state.
- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: FAIL.
- [ ] **Step 3: Implement** Hindley-Milner with union-find, one declaration group at a time. Pass an expected type down
  where there is one; literals take it. After each group, number variables that are still open become `i64` or `f64`. Only
  functions and literals are generalised. An expression with an error gets a type that fits everywhere, so that it causes
  no further errors. Tuple and option properties (`.fst`, `.0`, `.isSome`, `.length`, …) come from one table; if none fits,
  `x.name` tries a function `name` whose first parameter has the type of `x`. A named type with `where` counts as its base
  type. Commands have the types stated in the spec under "Printing or capturing".
- [ ] **Step 4: Run test `test-endo-frontend`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): infer plain types`.

### Task 10: Exhaustiveness and the other strict rules

**Files:**
- Create: `src/frontend/check/{Exhaustiveness.hpp,Exhaustiveness.cpp,Exhaustiveness_test.cpp,Rules.hpp,Rules.cpp,Rules_test.cpp}`

**Interfaces:**
- Consumes: `TypedFile`.
- Produces: `void checkExhaustiveness(TypedFile const&, Diagnostics&)`, `void checkRules(TypedFile const&, Diagnostics&)`.

- [ ] **Step 1: Write failing tests.** Exhaustiveness, with the missing pattern in the message:

  | Match on | Arms | Expected |
  |---|---|---|
  | `option<i64>` | `Some x` | `missing: None` |
  | `list<i64>` | `[]`, `[x]` | `missing: _ :: _ :: _` |
  | `(bool, bool)` | `(true, _)`, `(_, true)` | `missing: (false, false)` |
  | `i64` | `0`, `1` | `missing: any other value` |
  | `Shape` | `Circle r when r > 0.0`, `Point` | `missing: Circle _` |
  | `bool` | `true`, `false`, `_` | warning `never reached` on `_` |

  Rules:

  | Source | Message contains |
  |---|---|
  | `let (Some x) = o` | `use 'match'` |
  | an unused `result` as a statement | `result is not used` |
  | an unused `i64` as a statement in a file | `value is not used` |
  | a lambda or nested function using an outer `let mut` | `use a 'ref'` |
  | `ref (fun x -> x)`, and a `ref` of a record with a function field | `cannot hold a function` |
  | `type Knot = \| Knot of (Knot -> i64)`, also through a second type | `refers to itself in a function's argument` |
  | `f == g`, `[ref 1] == [ref 2]` | `cannot be compared` |
  | `shape.radius` where one case lacks it | `not every case` |
  | a disposable bound with plain `let` | `let use` |
  | `exit 1` inside a function | `only allowed at the top level of a script` |
  | an exported module function without parameter or result types | `spell out` |

- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: FAIL.
- [ ] **Step 3: Implement** exhaustiveness with Maranget's usefulness algorithm ("Warnings for pattern matching", 2007),
  which also yields the missing pattern and unreachable arms. Guarded arms do not count as covering. Limit the work per
  `match` to 100,000 steps and report `too complex to check` as an error beyond that.
- [ ] **Step 4: Run test `test-endo-frontend`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): check exhaustiveness and strict rules`.

### Task 11: Lowering to the typed tree

**Files:**
- Create: `src/frontend/check/{Lowering.hpp,Lowering.cpp,Lowering_test.cpp,Checker.hpp,Checker.cpp}`

**Interfaces:**
- Produces:

  ```cpp
  struct NotChecked { SourceRange range; std::string what; };          // e.g. "effects", "requires", "command"
  struct CheckResult
  {
      std::optional<typedtree::Tree> tree;     // absent after an error, or if the file uses a command
      std::vector<Diagnostic> diagnostics;
      std::vector<NotChecked> notChecked;
  };
  class Checker
  {
    public:
      Checker(Catalogue const& catalogue, ModuleSource& modules);
      [[nodiscard]] CheckResult check(std::string source, std::filesystem::path const& path);
  };
  ```

- [ ] **Step 1: Write failing tests** that compare `toText` with expected text:
  - `inc.endo` gives exactly `src/typedtree/testdata/inc.tree`.
  - `a / b` on `i64` has marks `divisionByZero` and `overflow`; on `u8` and for `%` only `divisionByZero`; on `f64`
    none. `xs[i]` has `index`; `u8 x` with `x: i64` has `narrowing`; `i64 x` with `x: u8` has none; `x ** y` has
    `negativeExponent` and `overflow`; `shiftLeft x n` has `shiftAmount`; `unreachable` has its own.
  - `map (add 1) xs` has a `partial`; `let h x = fun y -> x + y` has one parameter and a lambda capturing `x`;
    `h 1 2` is `callIndirect` around `callDirect`; `apply add 1` with `let apply f x = f x` is a `callIndirect` with one
    argument.
  - `let rec loop n = if n == 0 then 0 else loop (n - 1)` marks the call as `tail`; the same call inside a scope with
    `let use` does not.
  - `x?` in a function becomes a `match` with `exitWith`; a comprehension becomes calls of `map` and `filter`; `|>`,
    `>>`, `_`, `?.` and `?|` leave no trace.
  - Every tree from every positive test passes `validate`.
  - A function with `requires` gives a tree and one `NotChecked` entry; a file with `& git status` gives no tree, no
    error, and an entry `command`; a module with anything but
    definitions at its top level gives an entry `module top level`.
- [ ] **Step 2: Run test `test-endo-frontend`.** Expected: FAIL.
- [ ] **Step 3: Implement.** Marks come from `requiredMarks` (Task 2) and nowhere else. `Checker::check` runs parse,
  resolve, infer, rules, lower, and in debug builds validates the result.
- [ ] **Step 4: Run test `test-endo-frontend`.** Expected: PASS.
- [ ] **Step 5: Commit** `feat(frontend): lower checked files to the typed tree`.

### Task 12: `endo check`

**Files:**
- Create: `src/shell/{CheckCommand.hpp,CheckCommand.cpp,CheckCommand_test.cpp}`
- Modify: `src/shell/main.cpp` (dispatch next to `format`), `src/shell/CMakeLists.txt`, `src/shell/HelpPrinter.cpp`

**Interfaces:**
- Consumes: `Checker`.
- Produces: `int runCheckCommand(std::span<char const* const> args, core::platform::FileSystem const& fs, std::ostream& out,
  std::ostream& err)`.

  | Option | Effect |
  |---|---|
  | `FILE…` or a folder | checks each file, or every `.endo` file below the folder |
  | `--json` | one JSON object with `files`, each with `diagnostics`, `notChecked`, `duties` |
  | `--tree` | prints the typed tree's text form; exactly one file |

  Exit status: 0 without errors, 1 with errors, 2 for wrong usage or an unreadable file. `--forbid`, `--fresh` and
  `--signatures` belong to later plans and are unknown options for now.

- [ ] **Step 1: Write failing tests.** A correct file with two divisions and one `requires` exits 0 and its output ends
  with exactly:

  ```
  ok: 1 file, no errors
  not verified: 4 places still need a proof
  not checked yet: 1 clause
  ```

  Further: a type error exits 1 and prints the format of Task 4; `--json` output parses and has the same counts; a
  missing file exits 2 and names it; a folder checks files in sorted order; two files importing the same broken module
  report its error once.
- [ ] **Step 2: Run test `test-endo-shell`.** Expected: FAIL.
- [ ] **Step 3: Implement.** The existing `--check` flag stays as it is.
- [ ] **Step 4: Run test `test-endo-shell`,** then run `build/clang-debug/src/shell/endo check
  src/runtime/library/Prelude.endo`. Expected: PASS, and exit 0.
- [ ] **Step 5: Commit** `feat(shell): add endo check`.

### Task 13: Strict test corpus and documentation

**Files:**
- Create: `tests-strict/**`, `docs/language/strict/{index.md,types.md,files.md}`
- Modify: `src/endo-test/{TestFileParser.hpp,TestFileParser.cpp,TestExecutor.cpp,CMakeLists.txt}`,
  `.github/workflows/build.yml` (the `find` in "Check endo formatting"), `mkdocs.yml`, `AGENT.md`,
  `ROADMAP-Language.md`, `ROADMAP.md`

**Interfaces:**
- Produces: `TestMode::Check` for `# mode: check`: runs `Checker`, passes if there are no errors, or if every
  `# expect-error:` text appears. `# expect:` lines are kept and ignored, so that the port can run the same files later.
  New directive `# expect-marks: overflow divisionByZero` compares the kinds of all marks in order.

- [ ] **Step 1: Add the mode** with a passing and a failing sample in `tests-strict/meta/`, and register
  `add_test(NAME endo-test-strict COMMAND endo-test --dir "${CMAKE_SOURCE_DIR}/tests-strict")`.
- [ ] **Step 2: Convert existing tests** from `tests/{arithmetic,basics,functions,lambdas,let-in,lists,match,patterns,records,recursion,ref,types}`
  that run in mode `execute` and use neither commands nor `$`. Keep names and `# expect:` lines, set `# mode: check`. List
  the ones left out, each with a reason, in `tests-strict/README.md`. Also convert `examples/` and `data/completers/`
  to `tests-strict/examples/` and `tests-strict/completers/`, with `SshHosts.endo` as the spec describes.
- [ ] **Step 3: Run test `endo-test-strict`.** Expected: PASS. A converted file that reveals a checker bug gets a fix in the
  owning component and a unit test there, not a workaround in the file.
- [ ] **Step 4: Exclude** `./tests-strict/*` and `./src/runtime/library/*` from the CI formatting check; the formatter
  learns the strict syntax in plan 1.3. Run the workflow's `find … | xargs endo format --check` command locally.
  Expected: exit 0.
- [ ] **Step 5: Document.** `index.md` says what the strict language is, that it can be checked but not run yet, and shows
  `endo check`. `types.md` covers number types, literals and conversions; `files.md` covers file kinds, visibility and the
  "Which of today's features files keep" table. Every `endo` block has `<!-- endo-no-check -->`. Add the new directives and the
  two libraries to `AGENT.md`, and the status to both roadmaps.
- [ ] **Step 6: Run everything:** `ctest --preset clang-debug`, and the same with preset `clang-debug-agent`. Expected: PASS,
  and the results of `endo-test` and `endo-examples` are unchanged from before this plan.
- [ ] **Step 7: Commit** `test(strict): add the strict test corpus and documentation`. **Part C ends here.**

## Left for later plans

- 1.2: `uses` and effects, checking commands and modules' top-level code, local `ref` rules for `state`, `.endoi`
  generation, effects in the catalogue.
- 1.3: contracts, conditions, value parameters, lemmas, measures, their marks, the formatter, `--forbid`.
- Switch: running strict files, the prompt, LSP, converting all tests, removing `--check`.
