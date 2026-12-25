// SPDX-License-Identifier: Apache-2.0
// Expressions: operators, application, names, tuples and lists.
#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <functional>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/Utf8.hpp>
#include <frontend/syntax/CommandWord.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/ShellText.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

/// To which side a chain of operators of the same strength leans.
enum class Associativity : uint8_t
{
    Left,
    Right,
};

struct OperatorInfo
{
    Token kind;                  ///< The token.
    std::optional<BinaryOp> op;  ///< The operator; none for `..`, which makes a Range.
    Precedence precedence;       ///< How strongly it binds.
    Associativity associativity; ///< To which side a chain leans.
};

namespace
{
    using enum Associativity;

    constexpr auto Operators = std::array {
        OperatorInfo { .kind = Token::LeftArrow,
                       .op = BinaryOp::Assign,
                       .precedence = Precedence::Assign,
                       .associativity = Right },
        OperatorInfo { .kind = Token::ForwardPipe,
                       .op = BinaryOp::Pipe,
                       .precedence = Precedence::Pipe,
                       .associativity = Left },
        OperatorInfo { .kind = Token::GreaterGreater,
                       .op = BinaryOp::ComposeForward,
                       .precedence = Precedence::Compose,
                       .associativity = Left },
        OperatorInfo { .kind = Token::LessLess,
                       .op = BinaryOp::ComposeBackward,
                       .precedence = Precedence::Compose,
                       .associativity = Left },
        OperatorInfo { .kind = Token::PipePipe,
                       .op = BinaryOp::Or,
                       .precedence = Precedence::Or,
                       .associativity = Left },
        OperatorInfo { .kind = Token::AmpAmp,
                       .op = BinaryOp::And,
                       .precedence = Precedence::And,
                       .associativity = Left },
        OperatorInfo { .kind = Token::EqualEqual,
                       .op = BinaryOp::Equal,
                       .precedence = Precedence::Compare,
                       .associativity = Left },
        OperatorInfo { .kind = Token::NotEqual,
                       .op = BinaryOp::NotEqual,
                       .precedence = Precedence::Compare,
                       .associativity = Left },
        OperatorInfo { .kind = Token::Less,
                       .op = BinaryOp::Less,
                       .precedence = Precedence::Compare,
                       .associativity = Left },
        OperatorInfo { .kind = Token::LessEqual,
                       .op = BinaryOp::LessEqual,
                       .precedence = Precedence::Compare,
                       .associativity = Left },
        OperatorInfo { .kind = Token::Greater,
                       .op = BinaryOp::Greater,
                       .precedence = Precedence::Compare,
                       .associativity = Left },
        OperatorInfo { .kind = Token::GreaterEqual,
                       .op = BinaryOp::GreaterEqual,
                       .precedence = Precedence::Compare,
                       .associativity = Left },
        OperatorInfo { .kind = Token::ColonColon,
                       .op = BinaryOp::Cons,
                       .precedence = Precedence::Cons,
                       .associativity = Right },
        OperatorInfo { .kind = Token::At,
                       .op = BinaryOp::Append,
                       .precedence = Precedence::Append,
                       .associativity = Left },
        OperatorInfo { .kind = Token::DotDot,
                       .op = std::nullopt,
                       .precedence = Precedence::Range,
                       .associativity = Left },
        OperatorInfo {
            .kind = Token::Plus, .op = BinaryOp::Add, .precedence = Precedence::Add, .associativity = Left },
        OperatorInfo { .kind = Token::Minus,
                       .op = BinaryOp::Subtract,
                       .precedence = Precedence::Add,
                       .associativity = Left },
        OperatorInfo { .kind = Token::Star,
                       .op = BinaryOp::Multiply,
                       .precedence = Precedence::Multiply,
                       .associativity = Left },
        OperatorInfo { .kind = Token::Slash,
                       .op = BinaryOp::Divide,
                       .precedence = Precedence::Multiply,
                       .associativity = Left },
        OperatorInfo { .kind = Token::Percent,
                       .op = BinaryOp::Remainder,
                       .precedence = Precedence::Multiply,
                       .associativity = Left },
        OperatorInfo { .kind = Token::StarStar,
                       .op = BinaryOp::Power,
                       .precedence = Precedence::Power,
                       .associativity = Right },
    };

    /// @return Whether an argument looks like one of a command at the prompt.
    [[nodiscard]] bool isWord(Expr const& argument) noexcept
    {
        auto const* const unary = std::get_if<Unary>(&argument.node);
        auto const& word = unary != nullptr && unary->op == UnaryOp::Negate ? *unary->operand : argument;
        return std::holds_alternative<Name>(word.node) || std::holds_alternative<NumberLit>(word.node)
               || std::holds_alternative<StringLit>(word.node) || std::holds_alternative<BoolLit>(word.node);
    }

    /// An operator between conditions, and how a construct starts that does the same with an assignment.
    struct ConditionInfo
    {
        BinaryOp op;           ///< The operator.
        std::string_view text; ///< The same as it is written.
        std::string_view head; ///< The start of the construct.
    };

    constexpr auto Conditions = std::array {
        ConditionInfo { .op = BinaryOp::And, .text = "&&", .head = "if …" },
        ConditionInfo { .op = BinaryOp::Or, .text = "||", .head = "if not (…)" },
    };

    /// The operators in front of an operand.
    struct PrefixInfo
    {
        Token kind; ///< The token.
        UnaryOp op; ///< The operator.
    };

    constexpr auto PrefixOperators = std::array {
        PrefixInfo { .kind = Token::Minus, .op = UnaryOp::Negate },
        PrefixInfo { .kind = Token::Not, .op = UnaryOp::Not },
    };

    /// The operands of these operators and of looser ones are what a `_` without parentheses belongs to.
    constexpr auto LoosestInPlaceholder = Precedence::Or;

    /// @return The next stronger precedence.
    [[nodiscard]] constexpr Precedence above(Precedence precedence) noexcept
    {
        return static_cast<Precedence>(std::to_underlying(precedence) + 1);
    }

    /// @return Whether a number carries the minus of a subtraction, as in `n-1`. The lexer reads `-1` as
    ///         one number.
    [[nodiscard]] bool isSubtraction(SyntaxToken const& token) noexcept
    {
        return token.kind == Token::Number && token.text.starts_with('-') && !token.hasSpaceBefore;
    }

    /// @return Whether an expression is a number or another operand with a minus in front of it.
    [[nodiscard]] bool hasSign(Expr const& expr) noexcept
    {
        if (auto const* const number = std::get_if<NumberLit>(&expr.node))
            return number->text.starts_with('-');
        auto const* const unary = std::get_if<Unary>(&expr.node);
        return unary != nullptr && unary->op == UnaryOp::Negate;
    }

    /// @return Whether an expression is something that `<-` can change, as far as its form tells.
    [[nodiscard]] bool isAssignable(Expr const& expr) noexcept
    {
        return std::holds_alternative<Name>(expr.node) || std::holds_alternative<Field>(expr.node)
               || std::holds_alternative<ErrorExpr>(expr.node);
    }

    /// @return Whether an expression is a name, or a field or element of one, as far as its form tells.
    [[nodiscard]] bool isPlace(Expr const& expr) noexcept
    {
        auto const* place = &expr;
        while (true)
        {
            if (auto const* const field = std::get_if<Field>(&place->node); field != nullptr)
            {
                if (field->access != FieldAccess::Direct)
                    return false;
                place = field->base.get();
            }
            else if (auto const* const index = std::get_if<Index>(&place->node); index != nullptr)
            {
                place = index->base.get();
            }
            else
            {
                return std::holds_alternative<Name>(place->node)
                       || std::holds_alternative<ErrorExpr>(place->node);
            }
        }
    }

    /// @return What a field, an element or a `?` is taken from, or null for other expressions.
    [[nodiscard]] Expr const* baseOf(Expr const& expr) noexcept
    {
        if (auto const* const field = std::get_if<Field>(&expr.node))
            return field->base.get();
        if (auto const* const index = std::get_if<Index>(&expr.node))
            return index->base.get();
        auto const* const unary = std::get_if<Unary>(&expr.node);
        return unary != nullptr && unary->op == UnaryOp::Propagate ? unary->operand.get() : nullptr;
    }

    /// @return Whether an expression is a `|>` with its operands, without parentheses.
    [[nodiscard]] bool isPipe(Expr const& expr) noexcept
    {
        auto const* const binary = std::get_if<Binary>(&expr.node);
        return binary != nullptr && binary->op == BinaryOp::Pipe;
    }

    /// @return Whether an expression starts with a `_`, as `_.name` does.
    [[nodiscard]] bool startsWithPlaceholder(Expr const& expr) noexcept
    {
        auto const* first = &expr;
        while (auto const* const base = baseOf(*first))
            first = base;
        return std::holds_alternative<Placeholder>(first->node);
    }
} // namespace

/// @return The operator with two operands that a token is, or null if it is none.
OperatorInfo const* Parser::findOperator(SyntaxToken const& token) noexcept
{
    auto const kind = isSubtraction(token) ? Token::Minus : token.kind;
    return findRow(Operators, kind, &OperatorInfo::kind);
}

/// @return The operator that continues the current expression, or null if there is none.
OperatorInfo const* Parser::operatorHere()
{
    return isBoundary(peek()) || dividesLine() ? nullptr : findOperator(peek());
}

/// Reads the condition of a construct, or what stands in its place, and the word behind it. There is no
/// `<-` in it.
/// @param rule What it is.
/// @param opening The construct.
ExprPtr Parser::parseHead(HeadRule const& rule, Opening const& opening)
{
    auto const outerHeadLine = std::exchange(_headLine, std::nullopt);
    auto const start = peek().range;
    auto expr = ExprPtr {};
    {
        auto layout = headLayout(Place::Head);
        if (rule.closer == Word::Do)
            layout.terminator = Terminator::LoopHead;
        auto const scope = LayoutScope { *this, layout };
        expr = parseOperators(Precedence::Pipe);
        if (rule.closer == Word::With && at(Token::Comma))
            expr = parseTupleRest(start, std::move(expr), Precedence::Pipe);
    }
    if (atWord(rule.closer))
        take();
    else
        failMissingCloser(rule, opening);
    _headLine = outerHeadLine;
    return expr;
}

/// Reads the condition behind `when`.
ExprPtr Parser::parseGuard()
{
    auto const scope = LayoutScope { *this, headLayout(Place::Anywhere) };
    return parseOperators(Precedence::Pipe);
}

/// Reads operands and the operators between them, as long as these bind strongly enough.
/// @param loosest The weakest operator to take.
ExprPtr Parser::parseOperators(Precedence loosest)
{
    if (_failed)
        return errorExpr();
    auto const nesting = Nesting { *this };
    auto const start = peek().range;
    auto const placeholders = _placeholders.count;
    return parseOperatorsBehind(start, placeholders, parsePrefix(), loosest);
}

/// Reads operators and their right operands behind an operand that has been read.
/// @param start Where that operand starts.
/// @param placeholders The number of `_` in front of it.
/// @param left The operand.
/// @param loosest The weakest operator to take.
ExprPtr Parser::parseOperatorsBehind(SourceRange const& start,
                                     uint32_t placeholders,
                                     ExprPtr left,
                                     Precedence loosest)
{
    auto stage = PlaceholderBinder::Parentheses;
    auto const* info = operatorHere();
    while (info != nullptr && info->precedence >= loosest)
    {
        // If the first value of a pipe has a `_`, those in the stages mean the same.
        if (info->op == BinaryOp::Pipe && !isPipe(*left) && _placeholders.count == placeholders)
            stage = PlaceholderBinder::Operand;
        if (info->precedence < LoosestInPlaceholder)
            left = bindPlaceholders(std::move(left), placeholders);
        // The condition goes on, so the word behind it cannot be missing on the lines above.
        if (_layout.place == Place::Head && peek().isFirstOnLine)
            _headLine.reset();
        left = parseRightSide(*info, start, std::move(left), stage);
        info = operatorHere();
    }
    return loosest <= LoosestInPlaceholder ? bindPlaceholders(std::move(left), placeholders)
                                           : std::move(left);
}

/// @param expr What stands in front of the operator that has been read last.
/// @return The first word of the construct at the start of the expression if a further branch or arm of it
///         follows; otherwise nothing.
std::string_view Parser::splitConstruct(Expr const& expr) const noexcept
{
    auto const* first = &expr;
    while (auto const* const binary = std::get_if<Binary>(&first->node))
        first = binary->left.get();
    if (auto const* const conditional = std::get_if<If>(&first->node))
    {
        auto const column = first->range.column;
        auto const isSplit =
            !conditional->otherwise && (startsBranch(Word::Else, column) || startsBranch(Word::Elif, column));
        return isSplit ? "if" : "";
    }
    // If another `match` is open, the arm can belong to that.
    if (!at(Token::Pipe) || _armColumns.size() > _layout.firstArms)
        return {};
    if (std::holds_alternative<Match>(first->node))
        return "match";
    return std::holds_alternative<TryWith>(first->node) ? "try" : "";
}

/// Reads an operator and its right operand.
/// @param info The operator.
/// @param start Where the left operand starts.
/// @param left The left operand.
/// @param stage If it is a `|>` in parentheses, what binds the `_` of an argument such as `_.name`.
ExprPtr Parser::parseRightSide(OperatorInfo const& info,
                               SourceRange const& start,
                               ExprPtr left,
                               PlaceholderBinder stage)
{
    auto const* const condition = info.op == BinaryOp::Assign && _dialect == Dialect::Prompt
                                      ? std::get_if<Binary>(&left->node)
                                      : nullptr;
    auto const* const joint =
        condition == nullptr ? nullptr : findRow(Conditions, condition->op, &ConditionInfo::op);
    if (auto const* const name = joint == nullptr ? nullptr : std::get_if<Name>(&condition->right->node))
        fail(peek().range,
             std::format("'<-' cannot stand behind the '{}' of a condition", joint->text),
             std::format("write {} then {} <- …", joint->head, name->name));
    if (info.op == BinaryOp::Assign && !isAssignable(*left))
        fail(left->range,
             "the left side of '<-' cannot be changed",
             "only a variable made with 'let mut', and the 'value' of a 'ref', can be changed");
    if (isSubtraction(peek()))
        _cursor.splitMinus();
    auto const operatorToken = peek();
    auto const operatorRange = operatorToken.range;
    auto const isOnNewLine = isOperatorOnNewLine(operatorToken);
    auto const isInBrackets = _layout.surrounding != Surrounding::Statement;
    take();
    auto const spacing =
        info.op == BinaryOp::Subtract && operatorToken.hasSpaceBefore && !peek().hasSpaceBefore
            ? OperatorSpacing::TouchesRight
            : OperatorSpacing::Plain;
    // The function behind a `|>` at the end of a line may stand in the column of the block.
    if ((info.op == BinaryOp::Pipe || isInBrackets) && continuesConstruct(peek()) && !startsDefinition(peek())
        && !startsClause(peek()))
        _layout.anchor = peek().serial;
    continueLine();
    if (!info.op)
        return parseRange(start, std::move(left));
    auto const loosest = info.associativity == Right ? info.precedence : above(info.precedence);
    if (info.op == BinaryOp::Pipe)
        _placeholders.stage = stage;
    auto right = ExprPtr {};
    {
        // The next line in the column of this one must not silently become an argument.
        auto layout = _layout;
        if (isOnNewLine && isInBrackets)
            layout.column = std::max(layout.column, operatorToken.layoutColumn);
        auto const scope = LayoutScope { *this, layout };
        right = parseOperators(loosest);
    }
    if (isOnNewLine && isInBrackets)
        failBesideOperator(operatorToken);
    if (info.op == BinaryOp::Pipe)
        _placeholders.stage = PlaceholderBinder::Parentheses;
    if (auto const construct = isOnNewLine ? splitConstruct(*left) : ""; !construct.empty())
        failSplit(construct, operatorRange);
    if (info.op == BinaryOp::Power && hasSign(*left))
        checkSignedPower(*left, *right);
    return make<Expr>(
        spanFrom(start),
        Binary { .op = *info.op, .spacing = spacing, .left = std::move(left), .right = std::move(right) });
}

/// @param range A part of the source.
/// @param otherwise What stands for it if it is too long to show, or has more than one line.
std::string Parser::asWritten(SourceRange const& range, std::string_view otherwise) const
{
    constexpr auto MaxLength = uint32_t { 30 };
    if (range.line != range.endLine || range.endColumn - range.column > MaxLength)
        return std::string { otherwise };
    auto const line = _cursor.restOfLine(range);
    auto rest = line;
    for ([[maybe_unused]] auto const column: std::views::iota(range.column, range.endColumn))
    {
        if (rest.empty())
            break;
        rest.remove_prefix(firstCharacterOf(rest).length);
    }
    return std::string { line.substr(0, line.size() - rest.size()) };
}

/// Reports `-x ** 2`. In F# it is the square of -x, in mathematics and in Python it is below 0.
/// @param base What stands in front of the `**`, with its sign.
/// @param exponent What stands behind it.
void Parser::checkSignedPower(Expr const& base, Expr const& exponent)
{
    auto const signedBase = asWritten(base.range, "-x");
    auto plainBase = std::string_view { signedBase }.substr(1);
    plainBase.remove_prefix(std::min(plainBase.find_first_not_of(' '), plainBase.size()));
    auto const power = asWritten(exponent.range, "n");
    report(spanFrom(base.range),
           std::format("'{} ** {}' has two meanings", signedBase, power),
           std::format("write ({}) ** {} or -({} ** {})", signedBase, power, plainBase, power));
}

/// Reads the rest of `first..last` or `first..step..last` behind the first `..`.
ExprPtr Parser::parseRange(SourceRange const& start, ExprPtr first)
{
    auto step = ExprPtr {};
    auto last = parseOperators(above(Precedence::Range));
    if (at(Token::DotDot) && !isBoundary(peek()))
    {
        take();
        step = std::exchange(last, parseOperators(above(Precedence::Range)));
    }
    return make<Expr>(spanFrom(start),
                      Range { .first = std::move(first), .step = std::move(step), .last = std::move(last) });
}

ExprPtr Parser::parsePrefix()
{
    auto const* const prefix = findRow(PrefixOperators, peek().kind, &PrefixInfo::kind);
    if (prefix == nullptr)
        return parseApplication();

    auto const nesting = Nesting { *this };
    auto const start = peek().range;
    take();
    auto operand = parsePrefix();
    return make<Expr>(spanFrom(start), Unary { .op = prefix->op, .operand = std::move(operand) });
}

/// Reads a function with its arguments, or just an operand, and a `?|` behind it.
ExprPtr Parser::parseApplication()
{
    auto const start = peek().range;
    // It is about the arguments of this function, not about what stands in them.
    auto const stage = std::exchange(_placeholders.stage, PlaceholderBinder::Parentheses);
    auto expr = parsePostfix();
    if (isBehindValueOfPart())
        failBackgroundValue();
    else if (startsArgument())
        expr = parseArguments(start, std::move(expr), stage);
    _placeholders.stage = stage;
    if (at(Token::QuestionPipe) && !isBoundary(peek()))
        expr = parseFallback(start, std::move(expr));
    return expr;
}

/// Reads the arguments of a function, at least one.
/// @param start Where the function starts.
/// @param callee The function.
/// @param stage What binds the `_` of an argument such as `_.name` in parentheses.
ExprPtr Parser::parseArguments(SourceRange const& start, ExprPtr callee, PlaceholderBinder stage)
{
    auto arguments = std::vector<ExprPtr> {};
    while (startsArgument())
    {
        // If a word such as `then` is missing, this is probably the body.
        if (_layout.place == Place::Head && peek().isFirstOnLine && !_headLine)
            _headLine = _cursor.previousRange();
        arguments.push_back(parseArgument(stage));
        if (isBehindValueOfPart())
            failBackgroundValue();
    }
    auto const* const name = std::get_if<Name>(&callee->node);
    auto const maybeCommand =
        name != nullptr && !isCapitalized(name->name)
        && std::ranges::all_of(arguments, [](ExprPtr const& argument) { return isWord(*argument); });
    return make<Expr>(spanFrom(start),
                      Call { .callee = std::move(callee),
                             .arguments = std::move(arguments),
                             .maybeCommand = maybeCommand });
}

/// Reads a `?|` and what stands behind it.
ExprPtr Parser::parseFallback(SourceRange const& start, ExprPtr expr)
{
    take();
    auto layout = bodyLayout(BodyRole::Part);
    layout.division = _layout.division; // It has no names of its own.
    auto const scope = LayoutScope { *this, layout };
    auto fallback = parseExpr();
    return make<Expr>(
        spanFrom(start),
        Binary { .op = BinaryOp::Default, .left = std::move(expr), .right = std::move(fallback) });
}

/// @return Whether an argument starts at the current token, and not a clause or a second `where`.
bool Parser::startsArgument()
{
    auto const& token = peek();
    if (isBoundary(token) || token.word == Word::Let || isSubtraction(token)
        || (findPrimaryRule(token) == nullptr && !isForeignValue(token)))
        return false;
    if (canEndCondition(token) && hasOperandBehind())
        _clause = token.serial;
    return !startsClause(token) && !isTerminator(token);
}

/// @return Whether a token is a word that ends the current condition if an operand follows it. Otherwise it
///         is an argument.
bool Parser::canEndCondition(SyntaxToken const& token) const noexcept
{
    auto const isType = canClauseFollow() && _layout.terminator != Terminator::Enclosed;
    if (token.word == Word::Where)
        return isType;
    return (isType || _layout.terminator == Terminator::LoopHead) && isClauseWord(token);
}

/// @param token The token behind a word that can start a statement but is also a name, such as `assert`.
/// @return Whether an expression starts with it on the line of the word, and it does not continue one that
///         starts with the name.
bool Parser::startsOperand(SyntaxToken const& token) const noexcept
{
    auto const isIndex = token.kind == Token::BracketOpen && !token.hasSpaceBefore;
    return !token.isFirstOnLine && !isIndex && !isSubtraction(token) && canStartOperand(token);
}

/// @return Whether an operand can start with a token, whatever stands in front of it.
bool Parser::canStartOperand(SyntaxToken const& token) const noexcept
{
    return token.kind == Token::Not || isSign(token) || findPrimaryRule(token) != nullptr;
}

/// @return Whether a token is a minus with a space before it and none behind it, as in `f -x`.
bool Parser::isSign(SyntaxToken const& token) const noexcept
{
    auto const& range = token.range;
    return token.kind == Token::Minus && token.hasSpaceBefore
           && !_cursor.isSpaceAt({ .line = range.endLine,
                                   .column = range.endColumn,
                                   .endLine = range.endLine,
                                   .endColumn = range.endColumn });
}

/// Reads an argument. `_.name` is a function of its own there, as in `map _.name xs`.
/// @param stage Whether it is that also in parentheses. There it is only in the stages of a pipe, as in
///              `(xs |> map _.name)`, while `(print _.name)` is one function as a whole.
ExprPtr Parser::parseArgument(PlaceholderBinder stage)
{
    auto const placeholders = _placeholders.count;
    auto argument = parsePostfix();
    if (baseOf(*argument) == nullptr)
        return argument;
    auto const isFunction = stage == PlaceholderBinder::Operand && startsWithPlaceholder(*argument);
    return isFunction ? makePlaceholderLambda(std::move(argument), placeholders)
                      : bindPlaceholders(std::move(argument), placeholders);
}

/// Reads an operand and what follows it directly: `.name`, `?.name`, `?` and `[index]`.
ExprPtr Parser::parsePostfix()
{
    auto const start = peek().range;
    auto expr = parsePrimary();
    while (!isBoundary(peek()))
    {
        if (at(Token::Dot) || at(Token::QuestionDot))
        {
            expr = parseField(start, std::move(expr));
        }
        else if (at(Token::BracketOpen) && !peek().hasSpaceBefore)
        {
            expr = parseIndex(start, std::move(expr));
        }
        else if (at(Token::Question))
        {
            take();
            expr =
                make<Expr>(spanFrom(start), Unary { .op = UnaryOp::Propagate, .operand = std::move(expr) });
        }
        else
        {
            break;
        }
    }
    return expr;
}

/// Reads `.name`, `?.name` or `.0`.
ExprPtr Parser::parseField(SourceRange const& start, ExprPtr base)
{
    auto const access = at(Token::QuestionDot) ? FieldAccess::Optional : FieldAccess::Direct;
    take();
    auto const& token = peek();
    auto const isPosition =
        token.kind == Token::Number
        && std::ranges::all_of(token.text, [](char c) { return (c >= '0' && c <= '9') || c == '.'; });
    if (isBoundary(token) || (token.kind != Token::Identifier && !isPosition))
    {
        failExpected("the name of a field",
                     at(Token::BracketOpen) ? "an element is written xs[i], without a dot" : "");
        return base;
    }

    // The lexer reads the positions in `t.0.1` as the number 0.1.
    auto const text = token.text;
    auto range = token.range;
    take();
    for (auto const part: std::views::split(text, '.'))
    {
        auto name = std::string { part.begin(), part.end() };
        range.endLine = range.line;
        range.endColumn = isPosition ? range.column + static_cast<uint32_t>(name.size()) : range.endColumn;
        base = make<Expr>({ .line = start.line,
                            .column = start.column,
                            .endLine = range.endLine,
                            .endColumn = range.endColumn },
                          Field { .base = std::move(base), .name = std::move(name), .access = access });
        range.column = range.endColumn + 1;
    }
    return base;
}

/// Reads `[index]`.
ExprPtr Parser::parseIndex(SourceRange const& start, ExprPtr base)
{
    auto const opening = Opening { .text = "[", .range = peek().range };
    auto const scope = LayoutScope { *this, bracketLayout(Semicolon::EndsElement) };
    take();
    auto index = parseExpr();
    expect(Token::BracketClose,
           "to close",
           opening,
           at(Token::Semicolon) ? "to pass a list to a function, write a space before the '['" : "");
    return make<Expr>(spanFrom(start), Index { .base = std::move(base), .index = std::move(index) });
}

/// Makes a function of an expression with a `_` in it. Inside of parentheses these do that.
/// @param expr The expression.
/// @param countBefore The number of `_` in front of the expression.
ExprPtr Parser::bindPlaceholders(ExprPtr expr, uint32_t countBefore)
{
    if (_placeholders.binder == PlaceholderBinder::Parentheses || _placeholders.count == countBefore)
        return expr;
    return makePlaceholderLambda(std::move(expr), countBefore);
}

/// Makes a function of an expression with a `_` in it, which then belong to no other function.
/// @param expr The expression.
/// @param countBefore The number of `_` in front of the expression.
ExprPtr Parser::makePlaceholderLambda(ExprPtr expr, uint32_t countBefore)
{
    _placeholders.count = countBefore;
    auto const range = expr->range;
    return make<Expr>(range, PlaceholderLambda { .body = std::move(expr) });
}

/// @return How a token that starts an expression is read, or null if none starts with it.
Parser::PrimaryRule const* Parser::findPrimaryRule(SyntaxToken const& token) const noexcept
{
    static constexpr auto NameRule =
        PrimaryRule { .kind = Token::Identifier, .word = Word::None, .parse = &Parser::parseName };
    static constexpr auto Rules = std::array {
        PrimaryRule { .kind = Token::Number, .word = Word::None, .parse = &Parser::parseNumber },
        PrimaryRule { .kind = Token::String, .word = Word::None, .parse = &Parser::parseSingleQuoted },
        PrimaryRule { .kind = Token::DblQuoteStart, .word = Word::None, .parse = &Parser::parseDoubleQuoted },
        PrimaryRule { .kind = Token::FStringStart, .word = Word::None, .parse = &Parser::parseInterpolated },
        PrimaryRule { .kind = Token::RndOpen, .word = Word::None, .parse = &Parser::parseParen },
        PrimaryRule { .kind = Token::BracketOpen, .word = Word::None, .parse = &Parser::parseList },
        PrimaryRule { .kind = Token::BraceOpen, .word = Word::None, .parse = &Parser::parseBraces },
        PrimaryRule { .kind = Token::TypeVar, .word = Word::None, .parse = &Parser::parseValueParameter },
        PrimaryRule { .kind = Token::Ampersand, .word = Word::None, .parse = &Parser::parseCommand },
        PrimaryRule { .kind = Token::Identifier, .word = Word::True, .parse = &Parser::parseBool },
        PrimaryRule { .kind = Token::Identifier, .word = Word::False, .parse = &Parser::parseBool },
        PrimaryRule { .kind = Token::Identifier, .word = Word::Fun, .parse = &Parser::parseLambda },
        PrimaryRule { .kind = Token::Identifier, .word = Word::If, .parse = &Parser::parseIf },
        PrimaryRule { .kind = Token::Identifier, .word = Word::Lazy, .parse = &Parser::parseLazy },
        PrimaryRule { .kind = Token::Identifier, .word = Word::Let, .parse = &Parser::parseLetIn },
        PrimaryRule { .kind = Token::Identifier, .word = Word::Match, .parse = &Parser::parseMatch },
        PrimaryRule { .kind = Token::Identifier, .word = Word::Seq, .parse = &Parser::parseSeq },
        PrimaryRule { .kind = Token::Identifier, .word = Word::Try, .parse = &Parser::parseTry },
    };

    // What the prompt has besides, or reads differently.
    static constexpr auto PromptRules = std::array {
        PrimaryRule {
            .kind = Token::DblQuoteStart, .word = Word::None, .parse = &Parser::parseExpandedString },
        PrimaryRule { .kind = Token::DollarName, .word = Word::None, .parse = &Parser::parseVariable },
        PrimaryRule { .kind = Token::DollarBraceName, .word = Word::None, .parse = &Parser::parseVariable },
        PrimaryRule { .kind = Token::DollarQuestion, .word = Word::None, .parse = &Parser::parseExitCode },
        PrimaryRule { .kind = Token::DollarRndOpen, .word = Word::None, .parse = &Parser::parseSubstitution },
    };

    if (token.isName())
        return &NameRule;
    if (_dialect == Dialect::Prompt)
        if (auto const* const rule = findRow(PromptRules, token.kind, &PrimaryRule::kind))
            return rule;
    return findRowIf(
        Rules, [&](PrimaryRule const& rule) { return rule.kind == token.kind && rule.word == token.word; });
}

/// Reads an expression without operators.
ExprPtr Parser::parsePrimary()
{
    if (_failed)
        return errorExpr();
    // In a condition, a clause is no operand either, although its word can be a name.
    auto const isClause =
        isClauseWord(peek()) && !isBoundary(peek()) && canEndCondition(peek()) && hasOperandBehind();
    if (isClause)
        failClause(ClausePlace::InCondition);
    auto const* const rule = isBoundary(peek()) ? nullptr : findPrimaryRule(peek());
    if (rule != nullptr)
        return (this->*rule->parse)();

    failMissingExpr();
    return errorExpr();
}

/// A name, `unreachable`, or a `_`, which stands for the parameter of a function that is made later.
ExprPtr Parser::parseName()
{
    auto const range = peek().range;
    auto name = peek().text;
    take();
    if (name == "ref" && startsArgument())
    {
        // `ref` takes one operand, and binds more tightly than other functions: `f ref 0` is `f (ref 0)`.
        auto const nesting = Nesting { *this };
        auto callee = make<Expr>(range, Name { .name = std::move(name) });
        auto arguments = std::vector<ExprPtr> {};
        arguments.push_back(parseArgument(PlaceholderBinder::Parentheses));
        return make<Expr>(spanFrom(range),
                          Call { .callee = std::move(callee), .arguments = std::move(arguments) });
    }
    if (name == "unreachable")
        return make<Expr>(range, Unreachable {});
    if (name != "_")
        return make<Expr>(range, Name { .name = std::move(name) });
    ++_placeholders.count;
    return make<Expr>(range, Placeholder {});
}

/// `()`, `(a)` or `(a, b)`
ExprPtr Parser::parseParen()
{
    auto const opening = Opening { .text = "(", .range = peek().range };
    auto const outside =
        std::exchange(_placeholders, { .count = 0, .binder = PlaceholderBinder::Parentheses });
    auto const scope = LayoutScope { *this, bracketLayout(Semicolon::EndsStatement) };
    take();
    auto const lending = peek().word == Word::Mut ? std::optional { peek().range } : std::nullopt;
    if (lending)
        take();
    auto inner = at(Token::RndClose) && !lending ? ExprPtr {} : parseExpr();
    if (lending && !_failed && !isPlace(*inner))
        fail(inner->range,
             "only a name can be lent with 'mut', or a field or an element of one",
             "write 'let mut x = …' in front of it, and lend x");
    // Each argument is lent by itself: `f (mut a) (mut b)`.
    if (at(Token::Comma) && !lending)
        inner = parseTupleRest(opening.range, std::move(inner), Precedence::Assign);
    expect(Token::RndClose, "to close", opening);
    auto const count = std::exchange(_placeholders, outside).count;
    auto const range = spanFrom(opening.range);
    if (!inner)
        return make<Expr>(range, UnitLit {});

    auto const isTuple = std::holds_alternative<Tuple>(inner->node);
    if (isTuple)
        inner->range = range;
    if (count != 0)
    {
        auto const innerRange = inner->range;
        inner = make<Expr>(innerRange, PlaceholderLambda { .body = std::move(inner) });
    }
    return isTuple ? std::move(inner)
                   : make<Expr>(range, Paren { .inner = std::move(inner), .lending = lending });
}

/// Reads the elements of a tuple behind the first one.
/// @param start Where the tuple starts.
/// @param first Its first element.
/// @param loosest The weakest operator to take.
ExprPtr Parser::parseTupleRest(SourceRange const& start, ExprPtr first, Precedence loosest)
{
    auto elements = std::vector<ExprPtr> {};
    elements.push_back(std::move(first));
    while (at(Token::Comma))
    {
        take();
        elements.push_back(parseOperators(loosest));
    }
    return make<Expr>(spanFrom(start), Tuple { .elements = std::move(elements) });
}

/// Reports a list such as `[1, 2; 3]`. In F# its first element is a pair.
/// @param list The list.
/// @param separators The tokens behind its elements.
void Parser::checkSeparators(List const& list, std::span<SyntaxToken const> separators)
{
    auto const other = std::ranges::adjacent_find(separators, std::not_equal_to {}, &SyntaxToken::kind);
    if (other == separators.end())
        return;
    // With semicolons alone, and with a tuple for each group between them.
    auto flat = std::string {};
    auto grouped = std::string {};
    auto canShow = true;
    auto isInGroup = false;
    for (auto const index: std::views::iota(std::size_t { 0 }, list.elements.size()))
    {
        auto const text = asWritten(list.elements[index]->range, "");
        canShow = canShow && !text.empty();
        auto const isLast = index + 1 == list.elements.size();
        auto const opensGroup = !isInGroup && !isLast && separators[index].kind == Token::Comma;
        auto const closesGroup = isInGroup && (isLast || separators[index].kind == Token::Semicolon);
        flat += std::format("{}{}", text, isLast ? "" : "; ");
        grouped += std::format("{}{}{}", opensGroup ? "(" : "", text, closesGroup ? ")" : "");
        isInGroup = (isInGroup || opensGroup) && !closesGroup;
        if (!isLast)
            grouped += isInGroup ? ", " : "; ";
    }
    constexpr auto MaxLength = std::size_t { 60 };
    if (!canShow || grouped.size() > MaxLength)
    {
        flat = "a; b; c";
        grouped = "(a, b); c";
    }
    report(std::next(other)->range,
           "the elements of a list are separated by ';' or by ',', not by both",
           std::format("write [{}] or [{}]", flat, grouped));
}

/// `[a; b]` or `[for …]`
ExprPtr Parser::parseList()
{
    auto const opening = Opening { .text = "[", .range = peek().range };
    auto const scope = LayoutScope { *this, bracketLayout(Semicolon::EndsElement) };
    take();
    if (peek().word == Word::For)
        return parseComprehension(opening);

    auto list = List { .elements = {}, .separator = ListSeparator::Semicolon };
    auto separators = std::vector<SyntaxToken> {};
    while (!at(Token::BracketClose) && !_failed)
    {
        list.elements.push_back(parseExpr());
        if (!at(Token::Semicolon) && !at(Token::Comma))
            break;
        if (list.elements.size() == 1 && at(Token::Comma))
            list.separator = ListSeparator::Comma;
        separators.push_back(peek());
        take();
    }
    if (!_failed)
        checkSeparators(list, separators);
    // In a command, `[]]` is a set with a `]` in it, so the last one does not close the list.
    auto const& word = _cursor.previousText();
    if (!at(Token::BracketClose) && endsWithBracketSet(word))
        expect(
            Token::BracketClose,
            "to close",
            opening,
            std::format("the end of '{}' was read as a set with a ']' in it; write a space in front of the "
                        "last ']', or put the word in quotes",
                        shownCode(word)));
    else
        expect(Token::BracketClose, "to close", opening, "the elements of a list are separated by ';'");
    return make<Expr>(spanFrom(opening.range), std::move(list));
}

/// `for x in xs when c -> …`, up to the bracket.
ExprPtr Parser::parseComprehension(Opening const& opening)
{
    auto generators = std::vector<Generator> {};
    do
    {
        auto const start = Opening { .text = "for", .range = peek().range };
        generators.push_back(parseGenerator());
        expect(Token::Arrow, "after the list in", start, "write [for x in xs -> x]");
    } while (peek().word == Word::For);
    auto body = parseExpr();
    expect(Token::BracketClose, "to close", opening);
    auto const extraLevels = generators.size() - 1;
    return make<Expr>(spanFrom(opening.range),
                      Comprehension { .generators = std::move(generators), .body = std::move(body) },
                      extraLevels);
}

/// `for x in xs when c`
Generator Parser::parseGenerator()
{
    auto const opening = Opening { .text = "for", .range = peek().range };
    take();
    auto pattern = parsePattern();
    expectWord(Word::In, "in", "after the name in", opening);
    auto source = parseExpr();
    auto guard = ExprPtr {};
    if (atWord(Word::When))
    {
        take();
        guard = parseGuard();
    }
    return { .range = spanFrom(opening.range),
             .pattern = std::move(pattern),
             .source = std::move(source),
             .guard = std::move(guard) };
}

} // namespace endo::frontend::syntax
