// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/BuiltinCommands.hpp>
#include <frontend/syntax/CommandWord.hpp>
#include <frontend/syntax/LostNames.hpp>
#include <frontend/syntax/Natives.hpp>
#include <frontend/syntax/PromptLine.hpp>
#include <frontend/syntax/PromptStart.hpp>
#include <frontend/syntax/PromptWords.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <frontend/syntax/TokenCursor.hpp>
#include <frontend/syntax/WordScope.hpp>

namespace endo::frontend::syntax
{

struct ShellWordContext;

/// Reads a file. Always returns what could be parsed; problems are in `diagnostics`, and an ErrorExpr
/// or its like stands where something could not be read.
/// @param source The text of the file.
/// @param fileName Its name.
/// @param diagnostics Receives the errors.
/// @return The syntax tree.
[[nodiscard]] File parse(std::string source, std::string fileName, Diagnostics& diagnostics);

/// The node that stands for an expression, statement, pattern or type that could not be read.
template <typename Tree>
using ErrorNode =
    std::variant_alternative_t<std::variant_size_v<typename Tree::Node> - 1, typename Tree::Node>;
static_assert(std::is_same_v<ErrorNode<Expr>, ErrorExpr> && std::is_same_v<ErrorNode<Stmt>, ErrorStmt>
              && std::is_same_v<ErrorNode<Pattern>, ErrorPattern>
              && std::is_same_v<ErrorNode<TypeExpr>, ErrorType>);

/// The strength with which an operator binds, loosest first.
enum class Precedence : uint8_t
{
    Assign,
    Pipe,
    Compose,
    Or,
    And,
    Compare,
    Cons,
    Append,
    Range,
    Add,
    Multiply,
    Power,
    Prefix, ///< Above all operators with two operands.
};

/// A row of the table of operators with two operands.
struct OperatorInfo;

/// Reads one file by recursive descent.
///
/// **Errors.** The first error in a statement at the top level is reported and sets the parser to
/// failed. From then on peek() returns the end of the file and fail() does nothing, so every function
/// returns soon, with error nodes in place of what is missing. parseFile() then goes on at the next line
/// that starts a statement in the first column, and parseMembers() at one in the column of its module. No
/// function needs to check the results of another.
///
/// Before that, parseBlock() goes on at the next line of the block around the error, see recoverInBlock(). So
/// the rest of a function is there. The first error of a statement at the top level stays the only one that
/// is reported for it, since those behind it can follow from it.
///
/// **Layout.** isBoundary() tells whether a token on a new line ends the expression before it; it
/// compares the column with that of the block around it (see Layout). Three kinds of lines can belong to
/// one of several constructs that are open:
/// - One that begins with `|>`, `&&` or `||` belongs to the innermost body on lines of its own that it is far
///   enough right for. A body that begins on the line of its opener never takes one: the line applies to the
///   whole expression that the body belongs to (see bodyLayout()).
/// - An arm belongs to the `match` or `try` whose arms begin in its column (see startsArm()). A line with a
///   `|` further right belongs to the command at the end of the arm above it.
/// - An `else` or `elif` belongs to the innermost `if` that is not further right (see startsBranch()).
/// In brackets, only what has been opened in them counts.
///
/// **Clauses.** The words that start a clause can also be names, but a contract must not get lost because
/// of that: a line that begins with such a word and an operand is always a clause (see findClause()). It
/// ends every expression, and where no clause can stand, it is an error.
///
/// **Commands.** The cursor reads the words of a command differently (see ReadMode). Each function in
/// ParserCommand.cpp that reads an expression in a command switches to that mode and back again, so the
/// current token of a command has always been read as one.
///
/// **The prompt.** parseLine() reads the parts of a line one after the other. A line break ends a part,
/// unless it is a construct such as `let`, or the next line begins with `|`, `|>`, `&&` or `||`. The Division
/// in the Layout tells whether a `&&` ends the part. It stops at the first error.
///
/// **Depth.** make() counts the levels of the tree, and Nesting those of the recursion.
class Parser
{
  public:
    /// @param source The text of the file.
    /// @param fileName Its name.
    /// @param diagnostics Receives the errors; must outlive the parser.
    Parser(std::string source, std::string fileName, Diagnostics& diagnostics);

    /// Makes a parser for a line of the prompt.
    /// @param source The text of the line.
    /// @param scope The names in scope; must outlive the parser.
    /// @param diagnostics Receives the error; must outlive the parser.
    Parser(std::string source, WordScope const& scope, Diagnostics& diagnostics);

    /// Reads a line of the prompt. Can be called once, instead of parseFile().
    /// @param joiner The joiner of the first part.
    /// @return Its parts.
    [[nodiscard]] ParsedLine parseLine(Joiner joiner);

    /// See syntax::parseFirstPart().
    [[nodiscard]] FirstPart parseFirstPart(Joiner joiner, uint32_t freeLine);

    /// Reads the whole file. Can be called once.
    /// @return The syntax tree.
    [[nodiscard]] File parseFile();

    /// Reads the whole file as one that describes the runtime, see parseNatives(). Can be called once instead
    /// of parseFile().
    /// @return What could be read.
    [[nodiscard]] NativesFile parseNativesFile();

  private:
    /// @param scope At the prompt, the names in scope; null for files.
    Parser(std::string source, std::string fileName, WordScope const* scope, Diagnostics& diagnostics);

    // {{{ Helper types

    /// What a `;` does.
    enum class Semicolon : uint8_t
    {
        EndsStatement, ///< It separates statements, in blocks.
        EndsElement,   ///< It separates the elements of the list or record around the block.
    };

    /// Whether the condition of an `if` or the like is being read.
    enum class Place : uint8_t
    {
        Anywhere,
        Head, ///< In the condition; a word such as `then` has to follow.
    };

    /// What stands around the current expression, as far as it matters for a line that begins with `|>`, `&&`
    /// or `||`.
    enum class Surrounding : uint8_t
    {
        Statement, ///< No brackets.
        Brackets,  ///< Brackets. The line can be as far left as it likes, and a `fun` reaches to their end.
        Condition, ///< A condition in brackets. The same, but a `fun` is a part like others.
    };

    /// Which words end an expression, although they could be the name of an argument.
    enum class Terminator : uint8_t
    {
        None,
        Enclosed,  ///< None, in brackets inside of a clause or of the condition of a type.
        Clause,    ///< Those that start a clause, between the head and the body of a function.
        Because,   ///< The `because` of an `assume`.
        LoopHead,  ///< Those that start a clause, if an operand follows, behind a `while` or `for`.
        Condition, ///< The same and `where`, in the condition of a type or loop.
    };

    /// Which `&&` and `||` end a part of a line of the prompt. All others are operators on truth values.
    enum class Division : uint8_t
    {
        Never,          ///< None: in files, and wherever names can stand that the line does not know, such as
                        ///< parameters.
        BeforeCommands, ///< Those with a command behind them.
        BeforeParts,    ///< Also those with a function of the user that is called without `()`.
        Always,         ///< All, since a command stands in front of them.
    };

    /// Further right than every column.
    static constexpr auto NoColumn = std::numeric_limits<uint32_t>::max();

    /// The rules for line breaks at the current place. Every level of nesting saves one, so it is small.
    struct Layout
    {
        uint32_t column;      ///< A line that starts here or further left ends an expression. 0 in brackets.
        uint32_t blockColumn; ///< The column of the block around it. Bodies have to be further right.
        uint32_t anchor;      ///< The token that starts the current statement; it ends nothing.
        Semicolon semicolon;  ///< What a `;` does.
        uint32_t operatorColumn = 0;   ///< A line that begins with `|>`, `&&` or `||` belongs to the current
                                       ///< expression if it starts here or further right.
        uint32_t pipeColumn = 0;       ///< The same for a line that begins with `|` in a command.
        uint32_t ifColumn = NoColumn;  ///< The leftmost `if` that an `else` can belong to.
        uint32_t firstArms = 0;        ///< The first of _armColumns that counts.
        Place place = Place::Anywhere; ///< Where in a construct this is.
        Terminator terminator = Terminator::None;         ///< Which words end an expression.
        Surrounding surrounding = Surrounding::Statement; ///< What stands around it.
        Division division = Division::Never;              ///< Which `&&` and `||` end the part of the line.
        char closer = '\0'; ///< The `]` or `}` that ends the innermost brackets, if they are such, or the `)`
                            ///< of a `$(…)`.
    };

    /// Sets the layout and restores the one before.
    class LayoutScope
    {
      public:
        LayoutScope(Parser& parser, Layout layout):
            _parser { parser }, _saved { std::exchange(parser._layout, layout) }
        {
        }

        ~LayoutScope() { _parser._layout = _saved; }

        LayoutScope(LayoutScope const&) = delete;
        LayoutScope(LayoutScope&&) = delete;
        LayoutScope& operator=(LayoutScope const&) = delete;
        LayoutScope& operator=(LayoutScope&&) = delete;

      private:
        Parser& _parser;
        Layout _saved;
    };

    /// Sets what a `'` starts, from the next token on that is read, and restores what it was before.
    class TickScope
    {
      public:
        TickScope(Parser& parser, TickMeaning meaning):
            _parser { parser }, _saved { std::exchange(parser._ticks, meaning) }
        {
            _parser._cursor.setTickMeaning(meaning);
        }

        ~TickScope();

        TickScope(TickScope const&) = delete;
        TickScope(TickScope&&) = delete;
        TickScope& operator=(TickScope const&) = delete;
        TickScope& operator=(TickScope&&) = delete;

      private:
        Parser& _parser;
        TickMeaning _saved;
    };

    /// Counts a level of recursion, and fails if there are too many.
    class Nesting
    {
      public:
        explicit Nesting(Parser& parser);

        ~Nesting() { --_parser._nesting; }

        Nesting(Nesting const&) = delete;
        Nesting(Nesting&&) = delete;
        Nesting& operator=(Nesting const&) = delete;
        Nesting& operator=(Nesting&&) = delete;

      private:
        Parser& _parser;
    };

    /// What binds a `_`.
    enum class PlaceholderBinder : uint8_t
    {
        Operand,     ///< The operand of the nearest `|>`, `>>`, `<<` or `<-`, or the nearest argument.
        Parentheses, ///< The nearest parentheses.
    };

    /// The `_` that no function has been made for yet.
    struct Placeholders
    {
        uint32_t count = 0;                                       ///< How many there are.
        PlaceholderBinder binder = PlaceholderBinder::Operand;    ///< What binds them.
        PlaceholderBinder stage = PlaceholderBinder::Parentheses; ///< In parentheses, what binds the `_` of
                                                                  ///< an argument such as `_.name`.
    };

    /// The kind of string that is being read.
    enum class OpenString : uint8_t
    {
        None,
        Plain,
        Interpolated,
    };

    /// The construct that is being read, for messages: its first word or bracket and its place.
    struct Opening
    {
        std::string_view text;
        SourceRange range;
    };

    /// An expression or another statement; exactly one of them is set.
    struct Item
    {
        ExprPtr expr;
        StmtPtr stmt;
        SourceRange range; ///< Where it stands.
    };

    /// What a body is to the construct that it ends.
    enum class BodyRole : uint8_t
    {
        Part,  ///< A part of an expression, such as a branch.
        Arm,   ///< The body of an arm. It is a part, but a line that begins with `|` further right than the
               ///< arms continues a command at its end.
        Value, ///< The value of a definition. A line in the column of the statement that begins with an
               ///< operator belongs to it, since the definition itself has no value.
        Scope, ///< What stands behind `in`. The same holds, since the line can use the name. It may also
               ///< start in the column of the block.
        Function, ///< The body of a `fun`. It is a part, but reaches to the end of the brackets around it.
    };

    /// How the condition of a construct is read, or what stands in its place.
    struct HeadRule
    {
        Word closer;               ///< The word behind it.
        std::string_view text;     ///< The same as it is written.
        std::string_view relation; ///< How it belongs to the construct, such as `after the condition of`.
        std::string_view hint;     ///< What to do if it is missing.
    };

    /// What a comma behind a pattern does.
    enum class CommaMeaning : uint8_t
    {
        EndsPattern, ///< It does not belong to the pattern.
        Tuple,       ///< It separates the elements of a tuple, which needs no parentheses.
    };

    /// Whether a pattern in parentheses can have a type, as a parameter can.
    enum class Annotation : uint8_t
    {
        Forbidden,
        Allowed,
    };

    /// A pattern and the type behind it.
    struct AnnotatedPattern
    {
        PatternPtr pattern;
        TypePtr type;       ///< Null if there is none.
        Passing passing {}; ///< The word in front of the type.
    };

    /// A type and the word in front of it.
    struct PassedType
    {
        Passing passing {};
        TypePtr type;
    };

    /// What a `->` behind a type means.
    enum class ArrowMeaning : uint8_t
    {
        FunctionType, ///< It is part of the type.
        EndsType,     ///< The body of a lambda follows.
    };

    /// How the token that starts an expression is read.
    struct PrimaryRule
    {
        Token kind;                 ///< The token.
        Word word;                  ///< The word, if the token is one.
        ExprPtr (Parser::*parse)(); ///< Reads the expression.
    };
    /// How the word that starts a statement is read.
    struct StatementRule;

    /// How a clause is read, and what is wrong with one that stands where it cannot.
    struct ClauseRule;

    /// Where a clause stands that cannot stand there.
    enum class ClausePlace : uint8_t
    {
        Elsewhere,        ///< In a place that has nothing to do with it.
        AtLoop,           ///< Between the condition of a loop and its `do`, or behind its body.
        OnSameLine,       ///< In a loop, behind something else on the line.
        BesideOthers,     ///< In a loop, further left than the clause above it.
        BesideDefinition, ///< Between a head and its `=`, but not further right than the definition.
        BehindValue,      ///< Behind the value of a definition.
        BehindCondition,  ///< Behind the condition of a function type.
        InCondition,      ///< In a condition, where an operand has to stand.
    };

    /// What is wrong with a clause in such a place.
    struct ClauseMistake;

    /// What clauses belong to.
    enum class ClauseOwner : uint8_t
    {
        Function,
        Loop,
    };

    /// What has to follow a word on the same line so that it is not an ordinary name.
    enum class Follower : uint8_t
    {
        Anything, ///< The word is never a name; also a line break can follow.
        Name,
        CapitalizedName,
        Operand,  ///< An expression, see startsOperand().
        TypeWord, ///< The word `type`.
    };

    /// How the word that starts a declaration, or another statement whose word is also a name, is read,
    /// and what has to follow it.
    struct DeclarationRule;

    struct PartRule;

    // }}}
    // {{{ Tokens (Parser.cpp)

    [[nodiscard]] SyntaxToken const& peek() const noexcept { return _failed ? _end : _cursor.current(); }

    [[nodiscard]] bool at(Token kind) const noexcept { return peek().kind == kind; }

    void take();
    void noteToken();
    void noteRest();

    /// How many parts of a line to read.
    enum class PartCount : uint8_t
    {
        One,
        All,
    };

    [[nodiscard]] FirstPart parseParts(Joiner joiner, PartCount count);
    void readFirst();
    void findClause();
    [[nodiscard]] SyntaxToken const& behindWord();
    [[nodiscard]] bool hasOperandBehind();
    [[nodiscard]] bool startsClause(SyntaxToken const& token) const noexcept;
    [[nodiscard]] bool startsDefinition(SyntaxToken const& token) const noexcept;
    [[nodiscard]] bool isBoundary(SyntaxToken const& token) const noexcept;
    [[nodiscard]] bool isLayoutBoundary(SyntaxToken const& token) const noexcept;
    [[nodiscard]] bool isTerminator(SyntaxToken const& token) const noexcept;
    [[nodiscard]] static bool isOperatorOnNewLine(SyntaxToken const& token) noexcept;
    [[nodiscard]] bool continuesConstruct(SyntaxToken const& token) const noexcept;
    [[nodiscard]] bool atWord(Word word) const noexcept;
    [[nodiscard]] SourceRange spanFrom(SourceRange const& start) const noexcept;
    [[nodiscard]] Layout blockLayout() const noexcept;
    [[nodiscard]] Layout bodyLayout(BodyRole role) const noexcept;
    [[nodiscard]] uint32_t armPipeColumn(uint32_t otherwise) const noexcept;
    [[nodiscard]] bool isArmColumn(uint32_t column) const noexcept;
    [[nodiscard]] Layout headLayout(Place place) const noexcept;
    [[nodiscard]] Layout bracketLayout(Semicolon semicolon) const noexcept;
    [[nodiscard]] Layout fieldLayout(Semicolon semicolon) const noexcept;

    // }}}
    // {{{ Errors (ParserError.cpp)

    static constexpr auto UnclosedStringHint =
        std::string_view { "add the closing quote; if this one is meant to close a string, its opening quote "
                           "is missing" };

    /// The same for a string in the hole of an interpolated one.
    static constexpr auto UnclosedHoleHint =
        std::string_view { "if this quote ends the string around it, a '}' is missing before it" };

    void report(SourceRange range, std::string message, std::string hint = {});
    void fail(SourceRange range, std::string message, std::string hint = {});
    void failExpected(std::string_view expected, std::string_view hint = {});
    void failExpected(std::string_view what,
                      std::string_view relation,
                      Opening const& opening,
                      std::string_view hint = {});
    [[nodiscard]] static std::string partOf(std::string_view what,
                                            std::string_view relation,
                                            Opening const& opening);
    void failMissingCloser(HeadRule const& rule, Opening const& opening);
    void failIncurably(std::string_view expected);
    void failMissingExpr();
    void failMissingBody(std::string_view opener, Opening const& opening);
    void failTooDeep(SourceRange range);
    void failUnclosedString(SourceRange const& start, std::string_view hint = UnclosedStringHint);
    void failSingleQuotes();
    [[nodiscard]] bool failPrime();
    [[nodiscard]] bool failInvalidToken(std::optional<std::string> const& hint = std::nullopt);
    void failReservedAs();
    void failWordAsName();
    void expectWord(Word word,
                    std::string_view text,
                    std::string_view relation,
                    Opening const& opening,
                    std::string_view hint = {});
    void expect(Token kind, std::string_view relation, Opening const& opening, std::string_view hint = {});
    void inspectToken();
    void reportUnclosedComment();
    [[nodiscard]] std::vector<std::string> recover(uint32_t statement);
    void recoverIn(std::vector<StmtPtr>& statements, uint32_t statement);
    [[nodiscard]] uint32_t lineToSkipFrom(uint32_t statement,
                                          std::span<uint32_t const> columns) const noexcept;
    [[nodiscard]] bool canGoOnAt(uint32_t line) const noexcept;
    [[nodiscard]] std::optional<std::vector<std::string>> recoverInBlock(uint32_t statement);
    void failClause(ClausePlace place);
    [[nodiscard]] bool failMisplacedClause();
    [[nodiscard]] bool canClauseFollow() const noexcept;
    [[nodiscard]] std::string_view continueBodyHint() const noexcept;
    void failSplit(std::string_view construct, SourceRange const& operatorRange);
    void failOperatorBehindLoop(Opening const& opening);
    void failBesideOperator(SyntaxToken const& operatorToken);

    // }}}
    // {{{ Nodes

    /// Makes a node and numbers it. If the tree gets too high with it, that is an error, and an error
    /// node takes its place.
    /// @param range Where it stands.
    /// @param node What it is.
    /// @param extraLevels Levels that it stands for besides its own.
    template <typename Tree, typename Node>
    [[nodiscard]] std::unique_ptr<Tree> make(SourceRange range, Node node, std::size_t extraLevels = 0)
    {
        auto const height = heightBelow(node) + 1 + static_cast<uint32_t>(extraLevels);
        if (height > MaxDepth)
        {
            failTooDeep(range);
            // The nodes below were the last ones made, so their numbers are free again.
            _nodeCount = firstIdBelow(node, _nodeCount);
            if constexpr (std::is_same_v<Tree, Stmt>)
                return make<Stmt>(range, ErrorStmt { .names = namesDefinedBy(std::move(node)) });
            else
                return make<Tree>(range, ErrorNode<Tree> {});
        }
        auto tree = std::make_unique<Tree>(
            Tree { .id = NodeId { _nodeCount }, .range = range, .height = height, .node = std::move(node) });
        ++_nodeCount;
        return tree;
    }

    [[nodiscard]] ExprPtr errorExpr();
    [[nodiscard]] PatternPtr errorPattern();
    [[nodiscard]] StmtPtr toStatement(Item item);
    [[nodiscard]] ExprPtr toExpression(Item item, BlockStyle style);

    // }}}
    // {{{ Statements and blocks (ParserStmt.cpp)

    void endStatement();
    [[nodiscard]] Item parseItem();
    [[nodiscard]] Item readItem();
    [[nodiscard]] Item itemOf(ExprPtr expr);
    [[nodiscard]] Item itemOf(StmtPtr stmt);
    [[nodiscard]] bool hasNextStatement(BlockStyle style);
    [[nodiscard]] ExprPtr parseBlock(BlockStyle style, Item first);
    [[nodiscard]] ExprPtr parseBody(std::string_view opener,
                                    Opening const& opening,
                                    BodyRole role = BodyRole::Part);
    [[nodiscard]] Item parseWhile();
    [[nodiscard]] Item parseFor();
    [[nodiscard]] Item parseBreak();
    [[nodiscard]] Item parseContinue();
    [[nodiscard]] Item parseYield();
    [[nodiscard]] ExprPtr parseLoopBody(Opening const& opening, Clauses& clauses);

    // }}}
    // {{{ Patterns (ParserPattern.cpp)

    [[nodiscard]] PatternPtr parsePattern(CommaMeaning comma = CommaMeaning::Tuple);
    [[nodiscard]] PatternPtr parseAlternatives(SourceRange const& start,
                                               PatternPtr first,
                                               CommaMeaning comma);
    [[nodiscard]] PatternPtr parseTuplePatternRest(SourceRange const& start, PatternPtr first);
    [[nodiscard]] PatternPtr parsePatternElement();
    [[nodiscard]] PatternPtr parseConsPatternRest(SourceRange const& start, PatternPtr first);
    [[nodiscard]] PatternPtr parseAsPatternRest(SourceRange const& start, PatternPtr pattern);
    [[nodiscard]] PatternPtr parsePatternPrimary();
    [[nodiscard]] PatternPtr parseNamePattern();
    [[nodiscard]] PatternPtr parseLiteralPattern();
    [[nodiscard]] std::string parseDottedName();
    [[nodiscard]] PatternPtr parseConstructorPattern();
    [[nodiscard]] PatternPtr parseListPattern();
    [[nodiscard]] PatternPtr parseRecordPattern();
    [[nodiscard]] FieldPattern parseFieldPattern();
    [[nodiscard]] AnnotatedPattern parseParenPattern(Annotation annotation);

    // }}}
    // {{{ Types (ParserType.cpp)

    [[nodiscard]] TypePtr parseTypeAnnotation(ArrowMeaning arrow = ArrowMeaning::FunctionType);
    [[nodiscard]] TypePtr parseType(ArrowMeaning arrow = ArrowMeaning::FunctionType);
    [[nodiscard]] PassedType parsePassedType(ArrowMeaning arrow);
    [[nodiscard]] PassedType parsePassedAnnotation();
    [[nodiscard]] Passing parsePassing();
    void failMisplacedPassing(Passing passing, SourceRange const& range);
    [[nodiscard]] PassedType parseUnconditionedType(ArrowMeaning arrow = ArrowMeaning::FunctionType);
    [[nodiscard]] TypePtr parseFunctionType(SourceRange const& start,
                                            FunctionTypeParameter first,
                                            ArrowMeaning arrow);
    [[nodiscard]] FunctionTypeParameter parseFunctionTypeParameter();
    [[nodiscard]] TypePtr parseTypePrimary();
    [[nodiscard]] TypePtr parseNamedType();
    [[nodiscard]] std::vector<TypePtr> parseTypeArguments();
    [[nodiscard]] TypePtr parseTypeArgument();
    [[nodiscard]] bool startsValueArgument();
    [[nodiscard]] TypePtr parseParenType();
    [[nodiscard]] ExprPtr parseCondition();
    [[nodiscard]] ExprPtr parseTypeCondition(TypeExpr const* type);
    [[nodiscard]] EffectList parseEffects();
    [[nodiscard]] std::optional<uint32_t> parseLevel(std::string_view effect);
    [[nodiscard]] ProofLine parseProofLine(ProofWish wish);
    void failInnerType(std::string_view place);

    // }}}
    // {{{ Definitions and clauses (ParserLet.cpp)

    [[nodiscard]] Item parseLetItem();
    [[nodiscard]] StmtPtr parseLet();
    [[nodiscard]] bool isDefinedHere();
    [[nodiscard]] bool isPartOfPattern();
    void parseLetModifiers(Let& let);
    void failExportedFunction(SourceRange range);
    [[nodiscard]] Binding parseBinding(Opening const& opening, Let const& let);
    void checkSingleName(Let const& let, Pattern const& target);
    [[nodiscard]] StmtPtr parseProperty(Opening const& opening, Let const& modifiers);
    [[nodiscard]] std::vector<Parameter> parseParameters();
    [[nodiscard]] Parameter parseParameter();
    [[nodiscard]] static std::span<ClauseRule const> clauseRules() noexcept;
    [[nodiscard]] static bool isClauseWord(SyntaxToken const& token) noexcept;
    [[nodiscard]] static ClauseRule const* findClauseRule(SyntaxToken const& token,
                                                          ClauseOwner owner) noexcept;
    [[nodiscard]] bool startsClauseBehindParameters();
    [[nodiscard]] bool startsLoopClause();
    [[nodiscard]] Clauses parseClauses(ClauseOwner owner);

    // }}}
    // {{{ Declarations (ParserDecl.cpp)

    [[nodiscard]] DeclarationRule const* findDeclaration();
    [[nodiscard]] Item parseDeclaration(DeclarationRule const& rule);
    [[nodiscard]] bool isFollowedBy(Follower follower);
    void inspectStatementStart();
    [[nodiscard]] bool startsWithCommand() const noexcept;
    [[nodiscard]] bool failBareText();
    [[nodiscard]] bool failLineOfShell();
    [[nodiscard]] Identifier parseModuleName(std::string_view statement);
    void failOtherStatement(Stmt const& statement);
    void failNoDefinition(SourceRange range);
    [[nodiscard]] bool isBehindModule() const noexcept;
    [[nodiscard]] ExprPtr parseModuleBody(Opening const& opening);
    [[nodiscard]] ExprPtr parseMembers();
    [[nodiscard]] Item parseModuleDecl();
    [[nodiscard]] Item parseImport();
    [[nodiscard]] Item parseOpen();
    [[nodiscard]] Item parseAssert();
    [[nodiscard]] Item parseAssume();
    [[nodiscard]] Identifier parseIdentifier(std::string_view what);
    [[nodiscard]] Item parseTypeDecl();
    [[nodiscard]] Item parseMarkedType();
    [[nodiscard]] ExprPtr parseClosing();
    [[nodiscard]] Item parseTypeDecl(Opening const& opening, Identifier name);
    [[nodiscard]] std::vector<TypeParameter> parseTypeParameters();
    [[nodiscard]] RecordDecl parseRecordDecl();
    [[nodiscard]] bool startsUnion();
    [[nodiscard]] UnionDecl parseUnionDecl();
    [[nodiscard]] std::vector<FieldDecl> parseCaseParts();
    [[nodiscard]] AliasDecl parseAliasDecl();

    // }}}
    // {{{ Descriptions of the runtime (ParserNatives.cpp)

    void parseNativeItem(NativesFile& file);
    [[nodiscard]] NativeValue parseNativeValue();
    [[nodiscard]] ClosedType parseClosedType();
    [[nodiscard]] Identifier parseClosedBy();
    [[nodiscard]] HiddenType parseHiddenType();
    [[nodiscard]] StmtPtr parseNativeType();
    [[nodiscard]] Identifier parseMemberName(std::string_view what);

    // }}}
    // {{{ Lines of the prompt (ParserPrompt.cpp)

    [[nodiscard]] static PartRule const& partRuleOf(StartKind kind) noexcept;
    void startPart();
    void checkPathInComment();
    [[nodiscard]] LinePart parsePart(Joiner joiner);
    void placeInBackground(Item& item, Joiner joiner);
    void failBackgroundValue();
    [[nodiscard]] bool isBehindValueOfPart() const noexcept;
    void checkAddress(SourceRange const& word);
    [[nodiscard]] Item parseBareValue();
    [[nodiscard]] Item parseBareCommand();
    [[nodiscard]] Item finishCommand(SourceRange const& start, CommandExpr read);
    [[nodiscard]] Item parseUnitCall();
    [[nodiscard]] Item parseVariadicCall();
    void failProgramNeeded(SourceRange const& start, std::string const& name);
    [[nodiscard]] ExprPtr makeFixedArgument(CommandArgument argument, std::string const& name);
    [[nodiscard]] Item parseStructuredList();
    [[nodiscard]] CommandExpr readBareCommand();
    [[nodiscard]] ExprPtr makeResultValue(SourceRange const& range, ExprPtr expr);
    [[nodiscard]] ExprPtr makeText(CommandArgument argument);
    [[nodiscard]] ExprPtr makeName(CommandArgument argument);
    [[nodiscard]] ExprPtr parseBehindValue(SourceRange const& start, ExprPtr value);
    [[nodiscard]] std::string startingText(SourceRange const& place) const;
    [[nodiscard]] bool dividesLine();
    [[nodiscard]] bool endsPartOfLine();
    [[nodiscard]] bool startsMarkedCommand() const noexcept;
    void continueLine();
    void noteNameChange(CommandArgument const& program);
    void checkCommandAsValue(Opening const& opening, SourceRange const& name);
    void noteName(std::string_view name);
    void checkListFunction(Binding const& binding);

    // }}}
    // {{{ Words of the prompt (PromptWords.cpp)

    [[nodiscard]] static std::span<ExpansionRule const> expansionRules() noexcept;
    [[nodiscard]] ExprPtr expandText(RawString const& raw, ExpansionPlace place);
    [[nodiscard]] ExprPtr parseExpanded(ExpansionPlace place);
    [[nodiscard]] Redirect parseHereRedirect();
    [[nodiscard]] ExprPtr parseHereString();
    [[nodiscard]] ExprPtr parseHereDocument(TabHandling tabs);
    void takeHereInput(CommandExpr& command);

    // }}}
    // {{{ Variables of the environment at the prompt (ParserEnvironment.cpp)

    [[nodiscard]] bool isAtPartEnd() const noexcept;
    void addToValue(std::vector<WordPart>& parts, SyntaxToken piece);
    [[nodiscard]] EnvBinding parseAssignment();
    [[nodiscard]] std::vector<EnvBinding> parseAssignments();
    [[nodiscard]] Item parseExport();
    [[nodiscard]] Item parseExit();
    [[nodiscard]] Item parseVariables();
    void failAssignmentAlone(SourceRange const& start, std::string_view name);
    void checkVariablesOfFunction(SourceRange const& start);
    void checkVariablesOfStages(CommandExpr const& command,
                                SourceRange const& start,
                                SourceRange const& program);

    // }}}
    // {{{ Variables and outputs at the prompt (PromptVariables.cpp)

    [[nodiscard]] bool startsExpansion() const noexcept;
    [[nodiscard]] WordPart parseExpansion();
    void divideExpansion(CommandArgument& argument, Token kind, std::string const& name);
    void guardPath(CommandArgument& argument);
    void makeOneWord(CommandArgument& argument, std::string_view command);
    [[nodiscard]] ExprPtr makeNotEmpty(SourceRange const& range, std::string message, ExprPtr value);
    [[nodiscard]] std::string rootPathMessage(SourceRange const& lead) const;
    [[nodiscard]] ExprPtr parseVariable();
    [[nodiscard]] ExprPtr parseExitCode();
    [[nodiscard]] ExprPtr parseSubstitution();

    [[nodiscard]] ExprPtr parseExpandedString() { return parseExpanded(ExpansionPlace::Expression); }

    void checkSubstitutionEnd();
    void checkSubstitutedFunction();
    [[nodiscard]] bool failShellCommand(SyntaxToken const& program);
    void checkVariable(std::string_view name, SourceRange const& range);
    [[nodiscard]] ExprPtr makeVariable(std::string_view name, SourceRange const& range);
    [[nodiscard]] ExprPtr makeBuiltinCall(std::string_view function,
                                          SourceRange const& range,
                                          ExprPtr argument);
    [[nodiscard]] std::size_t readVariableIn(std::string_view rest,
                                             ExpansionPlace place,
                                             SourceRange range,
                                             std::vector<ExprPtr>& parts);
    [[nodiscard]] std::size_t readExitCodeIn(std::string_view rest,
                                             ExpansionPlace place,
                                             SourceRange range,
                                             std::vector<ExprPtr>& parts);
    [[nodiscard]] std::size_t readSubstitutionIn(std::string_view rest,
                                                 ExpansionPlace place,
                                                 SourceRange range,
                                                 std::vector<ExprPtr>& parts);

    // }}}
    // {{{ Commands (ParserCommand.cpp)

    [[nodiscard]] bool startsWord(SyntaxToken const& token) const noexcept;
    [[nodiscard]] ExprPtr parseCommand();
    [[nodiscard]] CommandExpr readCommand();
    void warnOfFunction(ProgramStage const& stage);
    [[nodiscard]] static BuiltinCommand const* builtinOf(ProgramStage const& stage) noexcept;
    [[nodiscard]] std::string quotedExpansion(SourceRange const& word) const;
    [[nodiscard]] CommandExpr readStages(CommandExpr command, std::string_view opener);
    void returnToCommand();
    void leaveCommand();
    void endCommand(CommandExpr const& command);
    void checkCommandToken(CommandExpr const& command);
    [[nodiscard]] bool failForeignPart(CommandPart part, SourceRange const& start);
    [[nodiscard]] ShellWordContext wordContext(CommandPart part) const noexcept;
    [[nodiscard]] static std::string textHint(std::string_view function, std::string_view text);
    [[nodiscard]] std::string addressHint() const;
    [[nodiscard]] static std::string assignmentHint(std::string_view variable, std::string_view value);
    [[nodiscard]] static std::string exportInFileHint(std::string_view binding);
    void checkComment(SyntaxToken const& token);
    [[nodiscard]] std::vector<EnvBinding> parseEnvironment();
    [[nodiscard]] ProgramStage parseProgramStage(std::string_view opener);
    void parseWords(ProgramStage& stage);
    void checkProgramName();
    [[nodiscard]] bool failForeignCommand();
    void failRedirect(SourceRange const& start,
                      std::string const& written,
                      std::string_view source,
                      Token symbol);
    [[nodiscard]] std::string forDialect(std::string message) const;
    void checkProgramParts(CommandArgument const& program);
    void checkComma(CommandArgument const& word);
    [[nodiscard]] FunctionStage parseFunctionStage();
    [[nodiscard]] ExprPtr parseCommandValue();
    [[nodiscard]] CommandArgument parseCommandArgument(CommandPart part);
    void checkBlankInDrivePath(CommandArgument const& argument);
    void refuseHereOperators(std::size_t firstToken);
    void refuseHereDocument(SourceRange const& place);
    void parseSplat(CommandArgument& argument, CommandPart part);
    void parseWordPart(std::vector<WordPart>& parts, CommandPart role);
    void checkWord(SyntaxToken const& token,
                   WordPosition position,
                   SourceRange const& start,
                   CommandPart part);
    void failEscape(SyntaxToken const& word,
                    WordPosition position,
                    CommandPart part,
                    WordMistake const& mistake);
    void checkBareWord(WordPosition position, SourceRange const& start, CommandPart part);
    [[nodiscard]] std::vector<WordPart> partsOf(SyntaxToken const& word, WordPosition position);
    void failConstructWord(SourceRange range, std::string_view word);
    [[nodiscard]] bool startsRedirect();
    void checkProcessSubstitution();
    [[nodiscard]] Redirect parseRedirect();
    void checkCommandInLet(Expr const& value);

    // }}}
    // {{{ Expressions (ParserExpr.cpp)

    [[nodiscard]] ExprPtr parseExpr() { return parseOperators(Precedence::Assign); }

    [[nodiscard]] ExprPtr parseOperators(Precedence loosest);
    [[nodiscard]] ExprPtr parseOperatorsBehind(SourceRange const& start,
                                               uint32_t placeholders,
                                               ExprPtr left,
                                               Precedence loosest);
    [[nodiscard]] ExprPtr parseHead(HeadRule const& rule, Opening const& opening);
    [[nodiscard]] ExprPtr parseGuard();
    [[nodiscard]] static OperatorInfo const* findOperator(SyntaxToken const& token) noexcept;
    [[nodiscard]] OperatorInfo const* operatorHere();
    [[nodiscard]] std::string_view splitConstruct(Expr const& expr) const noexcept;
    [[nodiscard]] ExprPtr parseRightSide(OperatorInfo const& info,
                                         SourceRange const& start,
                                         ExprPtr left,
                                         PlaceholderBinder stage);
    [[nodiscard]] ExprPtr parseRange(SourceRange const& start, ExprPtr first);
    [[nodiscard]] ExprPtr parsePrefix();
    [[nodiscard]] ExprPtr parseApplication();
    [[nodiscard]] ExprPtr parseArguments(SourceRange const& start, ExprPtr callee, PlaceholderBinder stage);
    [[nodiscard]] ExprPtr parseFallback(SourceRange const& start, ExprPtr expr);
    [[nodiscard]] bool startsArgument();
    [[nodiscard]] static bool isForeignValue(SyntaxToken const& token) noexcept;
    [[nodiscard]] bool canEndCondition(SyntaxToken const& token) const noexcept;
    [[nodiscard]] bool isSign(SyntaxToken const& token) const noexcept;
    [[nodiscard]] bool canStartOperand(SyntaxToken const& token) const noexcept;
    [[nodiscard]] bool startsOperand(SyntaxToken const& token) const noexcept;
    [[nodiscard]] ExprPtr parseArgument(PlaceholderBinder stage);
    [[nodiscard]] ExprPtr parsePostfix();
    [[nodiscard]] ExprPtr parseField(SourceRange const& start, ExprPtr base);
    [[nodiscard]] ExprPtr parseIndex(SourceRange const& start, ExprPtr base);
    [[nodiscard]] ExprPtr makePlaceholderLambda(ExprPtr expr, uint32_t countBefore);
    [[nodiscard]] ExprPtr bindPlaceholders(ExprPtr expr, uint32_t countBefore);
    [[nodiscard]] PrimaryRule const* findPrimaryRule(SyntaxToken const& token) const noexcept;
    [[nodiscard]] ExprPtr parsePrimary();
    [[nodiscard]] ExprPtr parseName();
    [[nodiscard]] std::string asWritten(SourceRange const& range, std::string_view otherwise) const;
    void checkSignedPower(Expr const& base, Expr const& exponent);
    void checkSeparators(List const& list, std::span<SyntaxToken const> separators);
    [[nodiscard]] ExprPtr parseParen();
    [[nodiscard]] ExprPtr parseTupleRest(SourceRange const& start, ExprPtr first, Precedence loosest);
    [[nodiscard]] ExprPtr parseList();
    [[nodiscard]] ExprPtr parseComprehension(Opening const& opening);
    [[nodiscard]] Generator parseGenerator();

    // }}}
    // {{{ Literals and strings (ParserLiteral.cpp)

    [[nodiscard]] ExprPtr parseNumber();
    [[nodiscard]] ExprPtr parseBool();
    [[nodiscard]] ExprPtr parseSingleQuoted();
    [[nodiscard]] ExprPtr parseDoubleQuoted();
    [[nodiscard]] ExprPtr parsePlainString();
    [[nodiscard]] EscapeText readEscapeIn(std::string_view text, std::size_t offset, SourceRange range);
    [[nodiscard]] ExprPtr parseInterpolated();
    [[nodiscard]] ExprPtr parseHole();
    [[nodiscard]] ExprPtr parseValueParameter();

    // }}}
    // {{{ Constructs that hold blocks (ParserControl.cpp)

    [[nodiscard]] ExprPtr parseBraces();
    [[nodiscard]] ExprPtr parseRecord(SourceRange const& start);
    [[nodiscard]] ExprPtr parseBracedBlock(SourceRange const& start);
    [[nodiscard]] bool startsField();
    [[nodiscard]] bool endField();
    [[nodiscard]] std::vector<FieldInit> parseFields(Opening const& opening);
    [[nodiscard]] bool startsBranch(Word word, uint32_t ifColumn) const noexcept;
    [[nodiscard]] ExprPtr parseIf();
    [[nodiscard]] ExprPtr parseMatch();
    [[nodiscard]] bool startsArm();
    void failBesideArms();
    [[nodiscard]] std::vector<Arm> parseArms(Opening const& opening);
    [[nodiscard]] ExprPtr parseTry();
    [[nodiscard]] ExprPtr parseLambda();
    [[nodiscard]] ExprPtr parseLazy();
    [[nodiscard]] ExprPtr parseSeq();
    [[nodiscard]] ExprPtr parseLetIn();

    // }}}

    TokenCursor _cursor;
    std::string _fileName;
    Diagnostics& _diagnostics;
    Dialect _dialect;                          ///< Whose rules the source follows.
    WordScope const* _scope;                   ///< At the prompt, the names in scope.
    Division _valueDivision = Division::Never; ///< Which `&&` and `||` end the current part if it is a value.
    NameChange _nameChange = NameChange::None; ///< Whether the current part can change them.
    std::vector<std::string> _assignedNames;   ///< The variables that the `NAME=value` in front of the
                                               ///< current one set.
    std::vector<std::string> _ownNames;        ///< What the current part has defined so far, except with
                                               ///< `let export`; also names that are out of scope again.
    uint32_t _listNames = 0;                   ///< How often the current part defines `ls` or `ps`.
    bool _isIncomplete = false;                ///< Whether the first error is that the text ends too early.
    SyntaxToken _end;                          ///< What peek() returns after an error.
    SourceRange _partStart;                    ///< At the prompt, the first token of the current part.
    std::vector<LineToken> _taken;             ///< At the prompt, the tokens so far.
    std::vector<SourceRange> _hereOperators;   ///< The `<<` that have their here-document.
    std::optional<uint32_t> _environmentColumn;      ///< In `& { NAME = … }`, the column of its statement.
    bool _failed = false;                            ///< Whether the current statement has an error.
    bool _hasReportedTab = false;                    ///< Tabs in the indentation are reported once.
    std::optional<SourceRange> _lastError;           ///< Where the last error was reported.
    std::optional<SourceRange> _lastDirectionChange; ///< Where inspectToken() found the last one.
    std::optional<uint32_t> _unclosedLine;           ///< The line of the string that is not closed, if any.
    /// Whether the last mistake is in brackets, whose other lines can look like statements.
    bool _hasFailedInBrackets = false;
    /// Whether a mistake in the current statement of the file or module has been reported. Others in it can
    /// follow from that one, so they are not reported.
    bool _isQuiet = false;
    uint32_t _searchedLine = 0; ///< Up to here, an inner block has looked for a line of its own to go on.
    OpenString _openString = OpenString::None; ///< The string that is being read.
    TickMeaning _ticks = TickMeaning::String;  ///< What a `'` starts at the current place.
    uint32_t _clause = 0;     ///< The last word that was found to start a clause, or a second `where`.
    uint32_t _peekedWord = 0; ///< The last word behind which behindWord() has looked.
    Layout _layout;
    std::vector<uint32_t> _memberColumns { 1 }; ///< Where the statements of the file and of the modules
                                                ///< around the current place start.
    std::vector<uint32_t> _armColumns;    ///< For each open `match` and `try`, the column of the first arm
                                          ///< that begins a line; 0 if there is none yet.
    std::optional<SourceRange> _headLine; ///< The last token of the first line of the current condition,
                                          ///< if the condition goes on with an argument in the next line.
    Placeholders _placeholders;
    uint32_t _nesting = 0;   ///< The levels of recursion.
    uint32_t _nodeCount = 0; ///< The number of nodes made so far.
};

} // namespace endo::frontend::syntax
