// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <frontend/syntax/TokenCursor.hpp>

namespace endo::frontend::syntax
{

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
    Cons,
    Append,
    Compare,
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
/// that starts a statement in the first column. No function needs to check the results of another.
///
/// **Layout.** isBoundary() tells whether a token on a new line ends the expression before it; it
/// compares the column with that of the block around it (see Layout).
///
/// **Depth.** make() counts the levels of the tree, and Nesting those of the recursion.
class Parser
{
  public:
    /// @param source The text of the file.
    /// @param fileName Its name.
    /// @param diagnostics Receives the errors; must outlive the parser.
    Parser(std::string source, std::string fileName, Diagnostics& diagnostics);

    /// Reads the whole file. Can be called once.
    /// @return The syntax tree.
    [[nodiscard]] File parseFile();

  private:
    // {{{ Helper types

    /// What a `;` does.
    enum class Semicolon : uint8_t
    {
        EndsStatement, ///< It separates statements, in blocks.
        EndsElement,   ///< It separates the elements of the list or record around the block.
    };

    /// The rules for line breaks at the current place.
    struct Layout
    {
        uint32_t column;      ///< A line that starts here or further left ends an expression. 0 in brackets.
        uint32_t blockColumn; ///< The column of the block around it. Bodies have to be further right.
        std::size_t anchor;   ///< The token that starts the current statement; it ends nothing.
        Semicolon semicolon;  ///< What a `;` does.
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
        Operand,     ///< The operand of the nearest `|>`, `>>`, `<<` or `<-`.
        Parentheses, ///< The nearest parentheses.
    };

    /// The `_` that no function has been made for yet.
    struct Placeholders
    {
        uint32_t count = 0;                                    ///< How many there are.
        PlaceholderBinder binder = PlaceholderBinder::Operand; ///< What binds them.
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

    /// Where a body on a new line may start.
    enum class BodyIndent : uint8_t
    {
        Deeper,      ///< Further right than the block around it.
        SameOrDeeper ///< Also in the same column, as behind `in`.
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
        TypePtr type; ///< Null if there is none.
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

    // }}}
    // {{{ Tokens (Parser.cpp)

    [[nodiscard]] SyntaxToken const& peek() const noexcept { return _failed ? _end : _cursor.current(); }

    [[nodiscard]] bool at(Token kind) const noexcept { return peek().kind == kind; }

    void take();
    [[nodiscard]] bool isBoundary(SyntaxToken const& token) const noexcept;
    [[nodiscard]] bool continuesConstruct(SyntaxToken const& token) const noexcept;
    [[nodiscard]] bool atWord(Word word) const noexcept;
    [[nodiscard]] SourceRange spanFrom(SourceRange const& start) const noexcept;
    [[nodiscard]] Layout bracketLayout(Semicolon semicolon) const noexcept;
    [[nodiscard]] Layout fieldLayout(Semicolon semicolon) const noexcept;

    // }}}
    // {{{ Errors (ParserError.cpp)

    static constexpr auto UnclosedStringHint =
        std::string_view { "add the closing quote; if this one is meant to close a string, its opening quote "
                           "is missing" };

    void report(SourceRange range, std::string message, std::string hint = {});
    void fail(SourceRange range, std::string message, std::string hint = {});
    void failExpected(std::string_view expected, std::string_view hint = {});
    void failExpected(std::string_view what,
                      std::string_view relation,
                      Opening const& opening,
                      std::string_view hint = {});
    void failMissingExpr();
    void failMissingBody(std::string_view opener, Opening const& opening);
    void failNotSupported(std::string_view what);
    void failTooDeep(SourceRange range);
    void failUnclosedString(SourceRange const& start, std::string_view hint = UnclosedStringHint);
    [[nodiscard]] bool failInvalidToken();
    void expectWord(Word word,
                    std::string_view text,
                    std::string_view relation,
                    Opening const& opening,
                    std::string_view hint = {});
    void expect(Token kind, std::string_view relation, Opening const& opening, std::string_view hint = {});
    void reportTab();
    void reportUnclosedComment();
    void recover(std::size_t statement);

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
    [[nodiscard]] Item itemOf(ExprPtr expr);
    [[nodiscard]] Item itemOf(StmtPtr stmt);
    [[nodiscard]] bool hasNextStatement(BlockStyle style);
    [[nodiscard]] ExprPtr parseBlock(BlockStyle style, Item first);
    [[nodiscard]] ExprPtr parseBody(std::string_view opener,
                                    Opening const& opening,
                                    BodyIndent indent = BodyIndent::Deeper);
    [[nodiscard]] Item parseLetItem();
    [[nodiscard]] StmtPtr parseLet();
    void parseLetModifiers(Let& let);
    [[nodiscard]] Binding parseBinding(Opening const& opening);
    [[nodiscard]] Item parseWhile();
    [[nodiscard]] Item parseFor();
    [[nodiscard]] Item parseBreak();
    [[nodiscard]] Item parseContinue();
    [[nodiscard]] Item parseYield();
    [[nodiscard]] std::vector<Parameter> parseParameters();
    [[nodiscard]] Parameter parseParameter();

    // }}}
    // {{{ Patterns (ParserPattern.cpp)

    [[nodiscard]] PatternPtr parsePattern();
    [[nodiscard]] PatternPtr parseSinglePattern();
    [[nodiscard]] PatternPtr parsePatternPrimary();
    [[nodiscard]] PatternPtr parseNamePattern();
    [[nodiscard]] PatternPtr parseLiteralPattern();
    [[nodiscard]] PatternPtr parseConstructorPattern();
    [[nodiscard]] AnnotatedPattern parseParenPattern(Annotation annotation);

    // }}}
    // {{{ What later stages of the parser fill in. For now these report that it is not supported.

    [[nodiscard]] TypePtr parseTypeAnnotation(ArrowMeaning arrow = ArrowMeaning::FunctionType);
    [[nodiscard]] TypePtr parseType(ArrowMeaning arrow);
    [[nodiscard]] bool startsDeclaration();
    [[nodiscard]] Item parseDeclaration();
    [[nodiscard]] bool startsClause() const noexcept;
    void parseClauses();
    [[nodiscard]] ExprPtr parseCommand();

    // }}}
    // {{{ Expressions (ParserExpr.cpp)

    [[nodiscard]] ExprPtr parseExpr() { return parseOperators(Precedence::Assign); }

    [[nodiscard]] ExprPtr parseOperators(Precedence loosest);
    [[nodiscard]] OperatorInfo const* operatorHere() const noexcept;
    [[nodiscard]] ExprPtr parseRightSide(OperatorInfo const& info, SourceRange const& start, ExprPtr left);
    [[nodiscard]] ExprPtr parseRange(SourceRange const& start, ExprPtr first);
    [[nodiscard]] ExprPtr parsePrefix();
    [[nodiscard]] ExprPtr parseApplication();
    [[nodiscard]] bool startsArgument() const noexcept;
    [[nodiscard]] ExprPtr parseArgument();
    [[nodiscard]] ExprPtr parsePostfix();
    [[nodiscard]] ExprPtr parseField(SourceRange const& start, ExprPtr base);
    [[nodiscard]] ExprPtr parseIndex(SourceRange const& start, ExprPtr base);
    [[nodiscard]] ExprPtr bindPlaceholders(ExprPtr expr, uint32_t countBefore);
    [[nodiscard]] static PrimaryRule const* findPrimaryRule(SyntaxToken const& token) noexcept;
    [[nodiscard]] ExprPtr parsePrimary();
    [[nodiscard]] ExprPtr parseName();
    [[nodiscard]] ExprPtr parseParen();
    [[nodiscard]] ExprPtr parseTupleRest(SourceRange const& start, ExprPtr first);
    [[nodiscard]] ExprPtr parseList();
    [[nodiscard]] ExprPtr parseComprehension(Opening const& opening);
    [[nodiscard]] Generator parseGenerator();

    // }}}
    // {{{ Literals and strings (ParserLiteral.cpp)

    [[nodiscard]] ExprPtr parseNumber();
    [[nodiscard]] ExprPtr parseBool();
    [[nodiscard]] ExprPtr parseSingleQuoted();
    [[nodiscard]] ExprPtr parseDoubleQuoted();
    [[nodiscard]] ExprPtr parseInterpolated();
    [[nodiscard]] ExprPtr parseHole();

    // }}}
    // {{{ Constructs that hold blocks (ParserControl.cpp)

    [[nodiscard]] ExprPtr parseBraces();
    [[nodiscard]] std::vector<FieldInit> parseFields(Opening const& opening);
    [[nodiscard]] ExprPtr parseIf();
    [[nodiscard]] ExprPtr parseMatch();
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
    SyntaxToken _end;                          ///< What peek() returns after an error.
    bool _failed = false;                      ///< Whether the current statement has an error.
    bool _hasReportedTab = false;              ///< Tabs in the indentation are reported once.
    std::optional<SourceRange> _lastError;     ///< Where the last error was reported.
    std::optional<uint32_t> _unclosedLine;     ///< The line of the string that is not closed, if any.
    OpenString _openString = OpenString::None; ///< The string that is being read.
    Layout _layout;
    Placeholders _placeholders;
    uint32_t _nesting = 0;   ///< The levels of recursion.
    uint32_t _nodeCount = 0; ///< The number of nodes made so far.
};

} // namespace endo::frontend::syntax
