// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <endo-language/ast/AST.hpp>
#include <endo-language/lexer/Lexer.hpp>
#include <endo-language/parser/DiagnosticsAdapter.hpp>

#include <CoreVM/CoreVM.hpp>

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace endo
{

class Parser
{
  public:
    explicit Parser(CoreVM::Runtime& runtime,
                    CoreVM::diagnostics::Report& report,
                    std::unique_ptr<Source> source);

    std::unique_ptr<ast::Statement> parse();

    /// Sets the source text for context snippets in error messages.
    void setSourceText(std::string_view source);

    /// Sets the names of the inline builtins that run inside the shell and never spawn a program
    /// (`rm`, `echo`; not `timeout`). An environment block (`& { NAME = value } cmd`) on a command
    /// made only of these is a syntax error. Without it, only directive builtins are recognised.
    void setInProcessCommands(std::unordered_set<std::string> names);

    /// Sets the known F# function names for bare top-level call dispatch.
    void setKnownFSharpFunctions(std::unordered_set<std::string> names);

    /// Sets the known variadic function names for shell-mode argument parsing at statement level.
    void setKnownVariadicFunctions(std::unordered_set<std::string> names);

    /// Sets the known unit function names for implicit calling at statement level.
    /// Bare references to these names at the shell prompt are wrapped as `f ()` calls.
    void setKnownUnitFunctions(std::unordered_set<std::string> names);

    /// Enables auto-display of bare expression results (for interactive REPL mode).
    void setAutoDisplay(bool enabled) noexcept { _autoDisplay = enabled; }

  private:
    /// Converts the current lexer location to CoreVM SourceLocation format.
    [[nodiscard]] CoreVM::SourceLocation currentLocation() const;

    /// Gets the context snippet for the current line.
    [[nodiscard]] std::optional<std::string> currentContextSnippet() const;

    [[nodiscard]] bool isEndOfBlock() const noexcept;
    [[nodiscard]] bool isEndOfStmt() const noexcept;
    [[nodiscard]] bool isParameterToken() const noexcept;

    std::unique_ptr<ast::Statement> parseBlock(std::string_view traceMessage = {});

    /// Parses statements in a block until indentation returns to or past the reference column.
    /// Used for loop bodies where the closing keyword has been eliminated.
    std::unique_ptr<ast::Statement> parseIndentedBlock(size_t referenceColumn);

    std::unique_ptr<ast::Statement> parseStmt();
    std::string consumeLiteral();
    std::unique_ptr<ast::WhileStmt> parseWhile();
    std::unique_ptr<ast::Statement> parseFor();
    std::unique_ptr<ast::ForInStmt> parseForIn(SourceLocationRange const& forLoc, size_t forColumn);
    std::unique_ptr<ast::BreakStmt> parseBreak();
    std::unique_ptr<ast::ContinueStmt> parseContinue();
    [[nodiscard]] bool isRedirectToken() const noexcept;
    [[nodiscard]] bool isNumberBeforeRedirect() const noexcept;

    bool parseRedirect(std::vector<std::unique_ptr<ast::InputRedirect>>& inputRedirects,
                       std::vector<std::unique_ptr<ast::OutputRedirect>>& outputRedirects,
                       std::vector<std::unique_ptr<ast::HereDocument>>& hereDocuments,
                       std::vector<std::unique_ptr<ast::HereString>>& hereStrings);

    std::unique_ptr<ast::ProgramCall> parseCall(bool piped = false);
    std::vector<std::unique_ptr<ast::Expr>> parseParameterList();
    std::unique_ptr<ast::SubstitutionExpr> parseCommandSubstitution();
    std::unique_ptr<ast::SubstitutionExpr> parseBacktickSubstitution();
    std::unique_ptr<ast::CommandFileSubst> parseProcessSubstitution(ast::ProcessSubstMode mode);
    std::unique_ptr<ast::ParamExpansionExpr> parseParamExpansion();
    std::unique_ptr<ast::TildeExpr> parseTildeExpansion();
    std::unique_ptr<ast::ArithExpansionExpr> parseArithmeticExpansion();
    std::unique_ptr<ast::Expr> parseInterpolatedString();
    std::unique_ptr<ast::Expr> parseFStringExpression();

    // Arithmetic expression parser (for $((expr)))
    std::unique_ptr<ast::ArithExpr> parseArithOr();
    std::unique_ptr<ast::ArithExpr> parseArithAnd();
    std::unique_ptr<ast::ArithExpr> parseArithBitOr();
    std::unique_ptr<ast::ArithExpr> parseArithBitXor();
    std::unique_ptr<ast::ArithExpr> parseArithBitAnd();
    std::unique_ptr<ast::ArithExpr> parseArithEquality();
    std::unique_ptr<ast::ArithExpr> parseArithComparison();
    std::unique_ptr<ast::ArithExpr> parseArithShift();
    std::unique_ptr<ast::ArithExpr> parseArithAddSub();
    std::unique_ptr<ast::ArithExpr> parseArithMulDiv();
    std::unique_ptr<ast::ArithExpr> parseArithPow();
    std::unique_ptr<ast::ArithExpr> parseArithUnary();
    std::unique_ptr<ast::ArithExpr> parseArithPrimary();

    // Type annotation parsing
    TypePtr parseType();     ///< Parses function types: baseType (-> type)*
    TypePtr parseBaseType(); ///< Parses primitive, generic, paren, tuple types

    /// Parses a typed parameter: bare identifier or `(name: type)`.
    /// @return The parsed TypedParameter, or std::nullopt if no parameter found.
    std::optional<ast::TypedParameter> parseTypedParameter();

    // F# style let bindings and expressions
    std::unique_ptr<ast::LetBindingStmt> parseLet();
    /// Converts a LetBindingStmt into a LetInExpr by attaching a body expression.
    static std::unique_ptr<ast::LetInExpr> convertToLetIn(std::unique_ptr<ast::LetBindingStmt> let,
                                                          std::unique_ptr<ast::Expr> body);
    /// Parses `let Name with get () = ... and set (v) = ...` property syntax.
    /// @param letColumn The column of the `let` keyword, used as indentation reference for multi-line bodies.
    std::unique_ptr<ast::LetBindingStmt> parsePropertyAccessors(ast::Visibility visibility,
                                                                ast::Mutability mutability,
                                                                std::string name,
                                                                std::optional<TypePtr> returnType,
                                                                size_t letColumn);
    std::unique_ptr<ast::LetInExpr> parseLetInExpr();
    std::unique_ptr<ast::LambdaExpr> parseLambda();
    std::unique_ptr<ast::MatchExpr> parseMatch();
    std::unique_ptr<ast::Expr> parseListLiteral();          ///< [1; 2; 3], [1..10], [for x in items -> x * 2]
    std::unique_ptr<ast::Expr> parseListLiteralTokenized(); ///< List literal when [ is BracketOpen token
    std::unique_ptr<ast::Expr> parseListComprehensionTokenized(); ///< List comprehension when [ is consumed
    std::unique_ptr<ast::Expr> parseComprehensionGenerator(); ///< Recursive: for VAR in SRC [when C] -> BODY
    std::unique_ptr<ast::Expr> parseListRangeFromContent(
        std::string_view content); ///< Helper for range expressions
    std::unique_ptr<ast::Expr> parseListElementFromString(
        std::string_view elemStr);                       ///< Helper to parse a list element
    std::unique_ptr<ast::Expr> parseListComprehension(); ///< [for x in source -> body]

    // F# expression parser (precedence climbing)
    // Precedence (low to high): |> || && comparisons .. +- */% ** unary application
    std::unique_ptr<ast::Expr> parseFSharpExpr();        // Entry point
    std::unique_ptr<ast::Expr> parseFSharpTupleExpr();   // Bare tuple: expr, expr, ...
    std::unique_ptr<ast::Expr> parseFSharpPipeline();    // |>
    std::unique_ptr<ast::Expr> parseFSharpComposition(); // >> <<
    std::unique_ptr<ast::Expr> parseFSharpOr();          // ||
    std::unique_ptr<ast::Expr> parseFSharpAnd();         // &&
    std::unique_ptr<ast::Expr> parseFSharpCons();        // :: (right-associative)
    std::unique_ptr<ast::Expr> parseFSharpComparison();  // == != < <= > >=
    std::unique_ptr<ast::Expr> parseFSharpRange();       // .. (range expression)
    std::unique_ptr<ast::Expr> parseFSharpAddSub();      // + -
    std::unique_ptr<ast::Expr> parseFSharpMulDivMod();   // * / %
    std::unique_ptr<ast::Expr> parseFSharpPow();         // **
    std::unique_ptr<ast::Expr> parseFSharpUnary();       // - !
    std::unique_ptr<ast::Expr> parseFSharpApplication(); // function application f x
    std::unique_ptr<ast::Expr> parseFSharpPostfix();     // postfix ? (error propagation)
    std::unique_ptr<ast::Expr> parseFSharpPrimary();     // literals, identifiers, (expr), fun ..., & command
    std::unique_ptr<ast::Expr> parseBlockExprOrRecord(); // { ... } — block, record literal, or record update
    std::unique_ptr<ast::Expr> parseBlockExpr();         // { let x = 1; x + 2 }

    /// Parses a sequence of F# expressions/let-bindings delimited by indentation (offside rule).
    /// Returns a single expression if only one item was parsed, or wraps in BlockExpr.
    /// @param referenceColumn The column of the enclosing keyword (e.g., `if`), used for indentation check.
    /// @param terminatorKeyword Optional keyword that terminates the sequence (e.g., "else").
    std::unique_ptr<ast::Expr> parseFSharpExprSequence(
        size_t referenceColumn, std::optional<std::string_view> terminatorKeyword = std::nullopt);
    std::unique_ptr<ast::Expr> parseShellCommandExpr(); // & git status (shell command in F# context)

    /// Parses the environment block of a shell command expression: `{ NAME = expr; ... }`.
    /// Expects the current token to be `{` and leaves the closing `}` as the current token, for the
    /// caller to consume once it has left F# mode, so that the program after it is lexed as a shell word.
    /// @return The bindings in source order, or std::nullopt after reporting a syntax error.
    std::optional<std::vector<ast::EnvBinding>> parseEnvBlock();
    std::unique_ptr<ast::Expr> parseExecPipeline(); // exec prog args | exec prog args
    std::unique_ptr<ast::Expr> parseTrailingPipeline(std::unique_ptr<ast::Expr> expr); // optional |> chain
    std::unique_ptr<ast::Expr> parseTryWith(); // try expr with ... | try expr finally ...

    // Module system

    /// Parses `import ModulePath` where ModulePath is a dotted PascalCase name.
    /// @return An ImportStmt with the resolved module path (e.g., "Math" or "Geometry.Circle").
    std::unique_ptr<ast::ImportStmt> parseImport();

    /// Parses `open ModulePath` or `open ModulePath with (name1, name2, ...)`.
    /// @return An OpenStmt with the module path and optional selective name list.
    std::unique_ptr<ast::OpenStmt> parseOpen();

    /// Parses `module Name = body... end` where Name is a PascalCase identifier.
    /// The body may contain let, type, import, open, and nested module declarations.
    /// @return A ModuleDeclStmt with the module name and body statements.
    std::unique_ptr<ast::ModuleDeclStmt> parseModuleDecl();

    /// Returns true if the next token after current is a PascalCase identifier.
    /// Used for directive disambiguation: `import Math` (module) vs `import requests` (shell).
    [[nodiscard]] bool nextIsPascalCaseIdentifier();

    /// Parses a dotted module path: Ident { "." Ident }.
    /// Handles both shell mode (dots in identifier) and F# mode (dots as separate tokens).
    /// @return The parsed dotted path string (e.g., "Geometry.Circle"), or empty on error.
    [[nodiscard]] std::string parseModulePath();

    // Type definitions (records and discriminated unions)
    std::unique_ptr<ast::Statement> parseTypeDefinition(); // type T = { ... } or type T = | A | B of int

    // Data source commands (open-json/open-csv/from-json/from-csv with 'as' type annotation)
    std::unique_ptr<ast::Expr> tryParseDataSource(std::unique_ptr<ast::Statement> stmt);

    /// Parses record field definitions: `{ name: type; age: int; score: int = 0 }`
    /// Shared between parseTypeDefinition and data source type annotations.
    std::vector<ast::DataSourceFieldDef> parseDataSourceFieldDefs();

    // Pattern parsing for match expressions
    // Grammar: pattern ::= or_pattern ('when' expr)?
    //          or_pattern ::= as_pattern ('|' as_pattern)*
    //          as_pattern ::= cons_pattern ('as' IDENT)?
    //          cons_pattern ::= primary ('::' cons_pattern)?
    //          primary ::= literal | IDENT | '_' | constructor | '(' tuple ')' | '[' list ']' | '{' record
    //          '}'
    std::unique_ptr<pattern::Pattern> parsePattern(); // Entry point (handles guards internally for MatchArm)
    std::unique_ptr<pattern::Pattern> parseOrPattern();      // `pat1 | pat2 | pat3`
    std::unique_ptr<pattern::Pattern> parseAsPattern();      // `pattern as name`
    std::unique_ptr<pattern::Pattern> parseConsPattern();    // `head :: tail`
    std::unique_ptr<pattern::Pattern> parsePrimaryPattern(); // Literals, identifiers, wildcards
    std::unique_ptr<pattern::Pattern> parseTuplePattern();   // `(a, b, c)`
    std::unique_ptr<pattern::Pattern> parseListPattern();    // `[a; b; c]` or `[a; rest...]`
    std::unique_ptr<pattern::Pattern> parseRecordPattern();  // `{ name; age = a }` (requires lexer extension)

    /// Check if the current token can start a pattern
    [[nodiscard]] bool canStartPattern() const;

    /// Check if looking at start of F# primary expression
    [[nodiscard]] bool isFSharpPrimary() const noexcept;

    /// Check if the current token is a binary operator (for placeholder lambda wrapping decisions).
    [[nodiscard]] bool isBinaryOperatorToken() const noexcept;

    /// Get current token column (1-based, for indentation tracking)
    [[nodiscard]] size_t currentTokenColumn() const noexcept;

    std::unique_ptr<ast::Expr> parseParameter();

    /// Parses a shell "word" — one or more adjacent parameter tokens without intervening whitespace.
    /// Adjacent tokens (e.g., `$LINES:$COLUMNS`) are combined into a single ConcatExpr.
    std::unique_ptr<ast::Expr> parseCompoundParameter();
    std::unique_ptr<ast::Statement> parsePrimaryStmt();
    std::unique_ptr<ast::Statement> parseLogicalExpr();
    std::unique_ptr<ast::Statement> parseCallPipeline();

    /// Converts a ProgramCall whose program name matches a directive builtin
    /// (cd, exit, export, set, unset, jobs, fg, bg, wait, read, bind, which)
    /// into the corresponding typed Builtin*Stmt AST node. Performs overload
    /// resolution against the directive overload table, validates arity, splat,
    /// and redirects, and reports a diagnostic on mismatch.
    /// Returns the original ProgramCall unchanged if program is not a directive
    /// builtin. Returns nullptr if a diagnostic was reported.
    std::unique_ptr<ast::Statement> tryConvertToDirectiveBuiltin(std::unique_ptr<ast::ProgramCall> call);

    /// Skips LineFeed and Semicolon tokens (newlines between continuation lines).
    /// Returns true if any were consumed.
    bool consumeNewlines();

    /// Multi-line command continuation helpers.
    ///
    /// Shell commands support three continuation forms:
    ///   1. Trailing operator: `foo |\n bar`, `foo &&\n bar`, `foo |>\n bar`
    ///      — handled by skipping LineFeeds after consuming the operator.
    ///   2. Leading operator: `foo\n  | bar`, `foo\n  |> bar`, etc.
    ///      — if we hit LineFeed and the next real token is a continuation
    ///        operator, drop the LineFeeds.
    ///   3. Indentation: `foo arg1\n     arg2` (arg2 strictly more indented
    ///      than the program name) — drop LineFeeds and resume argument
    ///      parsing.
    ///
    /// @return true if the LineFeed(s) were consumed and the lexer is now
    ///         positioned on a continuation operator (caller should let the
    ///         enclosing loop handle it).
    bool tryConsumeNewlinesBeforeContinuationOperator();

    /// Indented continuation for shell argument parsing.
    /// @param anchorColumn Column of the program name; continuation line's
    ///                     first token must be at a strictly greater column.
    /// @return true if LineFeed(s) were consumed and we're positioned on a
    ///         parameter/redirect token at col > anchorColumn.
    bool tryConsumeIndentedContinuation(size_t anchorColumn);

    bool tryConsumeToken(Token token);
    bool consumeOneOf(Token token);

    template <typename... T>
    bool consumeOneOf(Token a, T... tokens);

    template <typename... T>
    bool consumeUntilNotOneOf(T... token);

    void consumeDirective(const std::string& directive);

    // Brace expansion helpers
    [[nodiscard]] static bool containsGlobChars(std::string_view s);
    [[nodiscard]] static bool containsBracePattern(std::string_view s);
    [[nodiscard]] static size_t findMatchingBrace(std::string_view s, size_t start);
    [[nodiscard]] static std::vector<std::string> splitBraceItems(std::string_view content);
    [[nodiscard]] static std::vector<std::string> expandRange(std::string_view range);
    [[nodiscard]] static std::vector<std::string> expandBraces(std::string const& input);

    CoreVM::Runtime& _runtime;            // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members)
    CoreVM::diagnostics::Report& _report; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members)
    Lexer _lexer;
    std::string_view _sourceText;  ///< Original source text for context snippets
    int _backtickNestingLevel = 0; ///< Nesting level for backtick substitution
    std::unordered_set<std::string>
        _knownFSharpFunctions; ///< User-defined F# function names for bare call dispatch
    std::unordered_set<std::string>
        _knownVariadicFunctions; ///< Variadic function names for shell-mode argument parsing
    std::unordered_set<std::string>
        _knownUnitFunctions; ///< Unit function names for implicit calling at statement level
    std::unordered_set<std::string>
        _inProcessCommands; ///< Inline builtins that never spawn a program (see setInProcessCommands)

    /// Known record type names → field names (populated by parseTypeDefinition).
    std::unordered_map<std::string, std::vector<std::string>> _knownRecordTypes;

    /// Maps constructor names to (type name, variant index) for user-defined discriminated unions.
    std::unordered_map<std::string, std::pair<std::string, size_t>> _constructorLookup;

    /// Maps constructor names to their payload slot count.
    std::unordered_map<std::string, uint8_t> _constructorPayloadSlots;

    /// Metadata for a generic type definition (type name → param names + skeleton type).
    struct GenericTypeDef
    {
        std::vector<std::string> typeParams; ///< Type parameter names (e.g., {"a", "b"})
        bool isUnion = false;                ///< Whether this is a union or record type
    };

    /// Maps generic type names to their definitions (for type application in parseBaseType).
    std::unordered_map<std::string, GenericTypeDef> _genericTypeDefinitions;

    /// Active type parameter scope during type definition parsing.
    /// Maps type parameter names (e.g., "a") to TypeVarIds.
    std::unordered_map<std::string, TypeVarId> _typeParamScope;

    /// Counter for allocating unique TypeVarIds during type definition parsing.
    /// Uses high base to avoid collisions with type inferencer IDs (which start at 0).
    TypeVarId _nextParserTypeVarId = 10000;

    int _placeholderCount = 0;            ///< Number of `_` placeholders in current scope
    bool _placeholderScopeActive = false; ///< Suppresses postfix wrapping inside parens
    bool _autoDisplay = false;            ///< When true, bare expressions get displayResult=true (REPL mode)
};

// Template implementations
template <typename... T>
bool Parser::consumeOneOf(Token a, T... tokens)
{
    return consumeOneOf(a) || ((consumeOneOf(tokens) || ...));
}

template <typename... T>
bool Parser::consumeUntilNotOneOf(T... token)
{
    if (!consumeOneOf(token...))
        return false;

    while (consumeOneOf(token...))
        ;

    return true;
}

} // namespace endo
