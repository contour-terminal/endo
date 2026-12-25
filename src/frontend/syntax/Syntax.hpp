// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <variant>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/Command.hpp>
#include <typedtree/Types.hpp>

/// The syntax tree of a strict file. It keeps what was written: nothing is resolved, typed or
/// desugared.
///
/// Every struct that holds children lists the members that do in `Children`. forEachChild() works on
/// that list, so a new kind of node needs no change there.
namespace endo::frontend::syntax
{

/// Identifies an expression, statement, pattern or type within its file. The nodes of a file are
/// numbered from 0 without gaps.
enum class NodeId : uint32_t
{
};

/// The most levels that a tree has, counting expressions, statements, patterns and types. An error node
/// stands for what is deeper, so every step that works on a tree can recurse.
inline constexpr uint32_t MaxDepth = 256;

struct Stmt;
struct Pattern;
struct TypeExpr;

/// An owned statement. Null only where the member's description says so.
using StmtPtr = std::unique_ptr<Stmt>;
/// An owned pattern. Null only where the member's description says so.
using PatternPtr = std::unique_ptr<Pattern>;
/// An owned type. Null only where the member's description says so.
using TypePtr = std::unique_ptr<TypeExpr>;

// {{{ Types

/// One effect of a `uses` list, such as `fs.read`.
struct Effect
{
    SourceRange range;             ///< Where it stands.
    std::string name;              ///< Its name.
    std::optional<uint32_t> level; ///< The number behind it, as in `shared 10`.

    /// @return It as it is written.
    [[nodiscard]] std::string text() const { return level ? std::format("{} {}", name, *level) : name; }
};

/// `uses fs.read, net`, or `uses none`
struct EffectList
{
    SourceRange range;           ///< Where it stands, from the `uses` on.
    std::vector<Effect> effects; ///< The effects as written; empty for `none`.
};

/// Whether somebody checks the condition of a type that depends on values, such as that of `Below<3>`.
enum class ValueCondition : uint8_t
{
    None,  ///< It has none.
    Open,  ///< Nobody does so far. The parser never sets this and the next one, see liftConditions().
    Taken, ///< Clauses or functions do.
};

/// A type with a name, such as `i64` or `result<Config, Error>`. As an argument of another type, a name
/// without arguments can also be that of a value.
struct NamedType
{
    std::string name;               ///< The name, with the modules in front of it.
    std::vector<TypePtr> arguments; ///< What stands between `<` and `>`; empty if nothing was written.
    ValueCondition condition {};    ///< Of one with values among its arguments: who checks its condition.

    static constexpr auto Children = std::tuple { &NamedType::arguments };
};

/// `'a`: a type variable, or a value parameter such as the `'n` of `Vec<'a, 'n>`.
struct TickType
{
    std::string name; ///< The name without the tick.
};

/// `()`, which is the same as `unit`.
struct UnitType
{
};

/// `(a, b)`; the parentheses are part of it.
struct TupleType
{
    std::vector<TypePtr> elements; ///< At least two.

    static constexpr auto Children = std::tuple { &TupleType::elements };
};

using typedtree::Passing;

/// A parameter in a function type: a type, or `(name: type)`.
struct FunctionTypeParameter
{
    SourceRange range;  ///< Where it stands, with its parentheses.
    std::string name;   ///< The name that conditions can use; empty if not written.
    TypePtr type;       ///< The type.
    Passing passing {}; ///< The word in front of the type.

    static constexpr auto Children = std::tuple { &FunctionTypeParameter::type };
};

/// Whether something is written in parentheses of its own.
enum class Parentheses : uint8_t
{
    None,
    Around,
};

/// `a -> b -> result uses net`. The parts of one chain of arrows are in one node; if the result is a
/// FunctionType, that one was written in parentheses.
struct FunctionType
{
    std::vector<FunctionTypeParameter> parameters; ///< At least one.
    TypePtr result;                                ///< What stands behind the last arrow.
    std::optional<EffectList> uses;                ///< Its effects; none if not written.
    Parentheses parentheses {};                    ///< Whether it has some. Its range does not count them.

    static constexpr auto Children = std::tuple { &FunctionType::parameters, &FunctionType::result };
};

/// `type where condition`
struct ConditionedType
{
    TypePtr base;      ///< The type.
    ExprPtr condition; ///< What holds for each value, which is called `self`.

    static constexpr auto Children = std::tuple { &ConditionedType::base, &ConditionedType::condition };
};

/// A value as an argument of a type: a number, or an expression in parentheses. See also NamedType and
/// TickType.
struct ValueArgument
{
    ExprPtr value; ///< The value; null once a ValueFulfils has it.

    static constexpr auto Children = std::tuple { &ValueArgument::value };
};

/// Stands where a type could not be read. The error has been reported.
struct ErrorType
{
};

/// A type as written.
struct TypeExpr
{
    /// All kinds of types.
    using Node = std::variant<NamedType,
                              TickType,
                              UnitType,
                              TupleType,
                              FunctionType,
                              ConditionedType,
                              ValueArgument,
                              ErrorType>;

    NodeId id;         ///< Its number in the file.
    SourceRange range; ///< Where it stands.
    uint32_t height;   ///< The number of levels of the tree below and including it.
    Node node;         ///< What it is.
};

// }}}
// {{{ Patterns

/// Matches anything: `_`.
struct WildcardPattern
{
};

/// Matches anything and names it.
struct NamePattern
{
    std::string name; ///< The name.
};

/// Matches one value: a number, string or truth value, or `()`.
struct LiteralPattern
{
    ExprPtr literal; ///< The value; a literal expression.

    static constexpr auto Children = std::tuple { &LiteralPattern::literal };
};

/// Matches a tuple.
struct TuplePattern
{
    std::vector<PatternPtr> elements; ///< At least two.

    static constexpr auto Children = std::tuple { &TuplePattern::elements };
};

/// Matches a case of a union, such as `Some x` or `Empty`.
struct ConstructorPattern
{
    std::string name;    ///< The name of the case.
    PatternPtr argument; ///< What the case holds; null if nothing was written.

    static constexpr auto Children = std::tuple { &ConstructorPattern::argument };
};

/// Matches a list with as many elements as the pattern: `[a; b]`.
struct ListPattern
{
    std::vector<PatternPtr> elements; ///< One for each element of the list; may be empty.

    static constexpr auto Children = std::tuple { &ListPattern::elements };
};

/// Matches a list that is not empty: `head :: tail`.
struct ConsPattern
{
    PatternPtr head; ///< Matches the first element.
    PatternPtr tail; ///< Matches the list of the others.

    static constexpr auto Children = std::tuple { &ConsPattern::head, &ConsPattern::tail };
};

/// How a field is written in braces.
enum class FieldForm : uint8_t
{
    Bare,      ///< `name`, which means `name = name`.
    WithValue, ///< `name = value`
};

/// `name = pattern` in the braces of a RecordPattern.
struct FieldPattern
{
    SourceRange range;  ///< Where it stands.
    std::string name;   ///< The name of the field.
    FieldForm form;     ///< Whether the pattern was written.
    PatternPtr pattern; ///< What its value is matched with; for a bare `name` the NamePattern of that name.

    static constexpr auto Children = std::tuple { &FieldPattern::pattern };
};

/// Whether a RecordPattern says that the record has other fields.
enum class OtherFields : uint8_t
{
    Unmentioned, ///< `{ x; y }`
    Ignored,     ///< `{ x; _ }`
};

/// Matches a record: `{ x; y = 0; _ }`.
struct RecordPattern
{
    std::vector<FieldPattern> fields; ///< The fields as written.
    OtherFields others;               ///< Whether there is a `_` among them.

    static constexpr auto Children = std::tuple { &RecordPattern::fields };
};

/// Matches what one of several patterns matches: `a | b`.
struct OrPattern
{
    std::vector<PatternPtr> alternatives; ///< At least two.

    static constexpr auto Children = std::tuple { &OrPattern::alternatives };
};

/// Matches a pattern and names the whole value: `pattern as name`.
struct AsPattern
{
    PatternPtr pattern; ///< What the value is matched with.
    PatternPtr name;    ///< The NamePattern behind the `as`.

    static constexpr auto Children = std::tuple { &AsPattern::pattern, &AsPattern::name };
};

/// Stands where a pattern could not be read. The error has been reported.
struct ErrorPattern
{
};

/// A pattern.
struct Pattern
{
    /// All kinds of patterns.
    using Node = std::variant<WildcardPattern,
                              NamePattern,
                              LiteralPattern,
                              TuplePattern,
                              ConstructorPattern,
                              ListPattern,
                              ConsPattern,
                              RecordPattern,
                              OrPattern,
                              AsPattern,
                              ErrorPattern>;

    NodeId id;         ///< Its number in the file.
    SourceRange range; ///< Where it stands.
    uint32_t height;   ///< The number of levels of the tree below and including it.
    Node node;         ///< What it is.
};

// }}}
// {{{ Parts that expressions and statements share

/// What the unit of a literal measures.
enum class Quantity : uint8_t
{
    Size, ///< An amount of memory, as in `5MB`.
    Time, ///< A time span, as in `1.5h`.
};

/// The units of size and time literals.
enum class Unit : uint8_t
{
    Bytes,
    Kilobytes,
    Megabytes,
    Gigabytes,
    Terabytes,
    Milliseconds,
    Seconds,
    Minutes,
    Hours,
};

/// How a unit is written and what it measures.
struct UnitInfo
{
    Unit unit;             ///< The unit.
    std::string_view name; ///< As written behind the number.
    Quantity quantity;     ///< What it measures.
};

/// The units, in the order of Unit.
inline constexpr auto UnitInfos = std::array {
    UnitInfo { .unit = Unit::Bytes, .name = "B", .quantity = Quantity::Size },
    UnitInfo { .unit = Unit::Kilobytes, .name = "KB", .quantity = Quantity::Size },
    UnitInfo { .unit = Unit::Megabytes, .name = "MB", .quantity = Quantity::Size },
    UnitInfo { .unit = Unit::Gigabytes, .name = "GB", .quantity = Quantity::Size },
    UnitInfo { .unit = Unit::Terabytes, .name = "TB", .quantity = Quantity::Size },
    UnitInfo { .unit = Unit::Milliseconds, .name = "ms", .quantity = Quantity::Time },
    UnitInfo { .unit = Unit::Seconds, .name = "s", .quantity = Quantity::Time },
    UnitInfo { .unit = Unit::Minutes, .name = "min", .quantity = Quantity::Time },
    UnitInfo { .unit = Unit::Hours, .name = "h", .quantity = Quantity::Time },
};

/// Whether a parameter takes one argument or all that are left.
enum class ParameterKind : uint8_t
{
    Single,   ///< `x`
    Variadic, ///< `...xs`; the argument is a list.
};

/// A parameter of a function or lambda.
struct Parameter
{
    SourceRange range;  ///< Where it stands, with its parentheses.
    ParameterKind kind; ///< Whether it takes one argument.
    PatternPtr pattern; ///< What the argument is bound to.
    TypePtr type;       ///< Its type; null if not written.
    Passing passing {}; ///< The word in front of its type.

    static constexpr auto Children = std::tuple { &Parameter::pattern, &Parameter::type };
};

/// `| pattern when guard -> body`
struct Arm
{
    SourceRange range;  ///< Where it stands, from the `|` on.
    PatternPtr pattern; ///< What it matches.
    ExprPtr guard;      ///< The condition after `when`; null if there is none.
    ExprPtr body;       ///< What it does.

    static constexpr auto Children = std::tuple { &Arm::pattern, &Arm::guard, &Arm::body };
};

/// `name = value` in braces.
struct FieldInit
{
    SourceRange range; ///< Where it stands.
    std::string name;  ///< The name of the field.
    FieldForm form;    ///< Whether the value was written.
    ExprPtr value;     ///< Its value; for a bare `name` the Name with that name.

    static constexpr auto Children = std::tuple { &FieldInit::value };
};

/// The kinds of clauses with a condition.
enum class ClauseKind : uint8_t
{
    Requires,  ///< What holds for the arguments.
    Ensures,   ///< What holds for the result.
    Invariant, ///< What holds before and after each round of a loop.
    Decreases, ///< What gets smaller with each call of itself, or each round.
};

/// `requires condition` or the like
struct Clause
{
    SourceRange range; ///< Where it stands, from the word on.
    ClauseKind kind;   ///< Which one it is.
    ExprPtr condition; ///< The condition, or the measure of `decreases`.
    /// If it is the `where` in the type of a parameter or result, the node that `self` means: the pattern of
    /// the parameter, or the body. The parser never sets it, see liftConditions().
    std::optional<NodeId> self = std::nullopt;

    static constexpr auto Children = std::tuple { &Clause::condition };
};

/// What stands between the head and the body of a function, or at the start of the body of a loop.
struct Clauses
{
    std::optional<EffectList> uses; ///< The effects; none if not written. A loop has none.
    std::vector<Clause> conditions; ///< The others in order.

    static constexpr auto Children = std::tuple { &Clauses::conditions };
};

// }}}
// {{{ Expressions

/// A number, with its unit if it has one.
struct NumberLit
{
    std::string text;         ///< As written, with a leading `-` if it is part of the number.
    std::optional<Unit> unit; ///< The unit behind it, as in `5MB`.
};

/// A string, or the text between two holes of an interpolated string.
struct StringLit
{
    std::string value; ///< The text it stands for, without quotes and escapes.
};

/// `true` or `false`
struct BoolLit
{
    bool value; ///< Which of the two.
};

/// `()`
struct UnitLit
{
};

/// A name, also `Some`, `None`, `Ok`, `Error` and `ref`.
struct Name
{
    std::string name; ///< The name.
};

/// A built-in function, whatever the program defines. Only the parser makes it, where it rewrites a line of
/// the prompt: the `ls` of `ls src` is the built-in one, also if a function `ls` is in scope.
struct BuiltinName
{
    std::string name; ///< Its name, with the module in front if it is in one.
};

/// `'n` in a condition: the value parameter of a type.
struct ValueParameter
{
    std::string name; ///< The name without the tick.
};

/// Whether a value fulfils the condition of a type that depends on other values, such as `Below<3>`. The
/// parser never makes it, see liftConditions().
struct ValueFulfils
{
    ExprPtr value;               ///< What is looked at.
    std::string name;            ///< The name of the type, for messages.
    NodeId type;                 ///< The NamedType.
    std::vector<ExprPtr> values; ///< The values among its arguments, in their order.

    static constexpr auto Children = std::tuple { &ValueFulfils::value, &ValueFulfils::values };
};

/// A `_` that stands for the parameter of the PlaceholderLambda around it.
struct Placeholder
{
};

/// A function written with `_`, as in `(_ + 1)`. Every `_` in it is the same parameter.
struct PlaceholderLambda
{
    ExprPtr body; ///< The expression that contains the `_`.

    static constexpr auto Children = std::tuple { &PlaceholderLambda::body };
};

/// An expression in parentheses.
struct Paren
{
    ExprPtr inner; ///< What stands between them.
    /// The `mut` in `f (mut x)`: the function may change what the name, field or element holds.
    std::optional<SourceRange> lending;

    static constexpr auto Children = std::tuple { &Paren::inner };
};

/// `(a, b)`; the parentheses are part of it, except for the subject of a `match`.
struct Tuple
{
    std::vector<ExprPtr> elements; ///< At least two.

    static constexpr auto Children = std::tuple { &Tuple::elements };
};

/// What separates the elements of a list.
enum class ListSeparator : uint8_t
{
    Semicolon, ///< `[a; b]`, also for lists with less than two elements.
    Comma,     ///< `[a, b]`
};

/// `[a; b]`. A list written as a range, `[1..5]`, has the Range as its only element.
struct List
{
    std::vector<ExprPtr> elements; ///< The elements in order.
    ListSeparator separator;       ///< What stands behind the first element.

    static constexpr auto Children = std::tuple { &List::elements };
};

/// `first..last` or `first..step..last`
struct Range
{
    ExprPtr first; ///< The first value.
    ExprPtr step;  ///< The distance; null if not written.
    ExprPtr last;  ///< The bound.

    static constexpr auto Children = std::tuple { &Range::first, &Range::step, &Range::last };
};

/// `for pattern in source when guard`
struct Generator
{
    SourceRange range;  ///< Where it stands.
    PatternPtr pattern; ///< What each element is bound to.
    ExprPtr source;     ///< Where the elements come from.
    ExprPtr guard;      ///< The condition after `when`; null if there is none.

    static constexpr auto Children =
        std::tuple { &Generator::pattern, &Generator::source, &Generator::guard };
};

/// `[for x in xs -> for y in ys -> x + y]`
struct Comprehension
{
    std::vector<Generator> generators; ///< At least one, the outermost first.
    ExprPtr body;                      ///< The element.

    static constexpr auto Children = std::tuple { &Comprehension::generators, &Comprehension::body };
};

/// `{ name = value; … }`
struct Record
{
    std::vector<FieldInit> fields; ///< The fields as written.

    static constexpr auto Children = std::tuple { &Record::fields };
};

/// `{ base with name = value; … }`
struct Update
{
    ExprPtr base;                  ///< The record that is copied.
    std::vector<FieldInit> fields; ///< The fields that differ.

    static constexpr auto Children = std::tuple { &Update::base, &Update::fields };
};

/// `$"text {expression} text"`
struct Interpolation
{
    std::vector<ExprPtr> parts; ///< The texts as StringLit, and what stands in the holes, in order.

    static constexpr auto Children = std::tuple { &Interpolation::parts };
};

/// The operators with one operand.
enum class UnaryOp : uint8_t
{
    Negate,    ///< `-x`
    Not,       ///< `!x`
    Propagate, ///< `x?`
};

/// An operator with one operand.
struct Unary
{
    UnaryOp op;      ///< The operator.
    ExprPtr operand; ///< The operand.

    static constexpr auto Children = std::tuple { &Unary::operand };
};

/// The operators with two operands.
enum class BinaryOp : uint8_t
{
    Assign,          ///< `<-`
    Pipe,            ///< `|>`
    ComposeForward,  ///< `>>`
    ComposeBackward, ///< `<<`
    Or,              ///< `||`
    And,             ///< `&&`
    Cons,            ///< `::`
    Append,          ///< `@`
    Equal,           ///< `==`
    NotEqual,        ///< `!=` or `<>`
    Less,            ///< `<`
    LessEqual,       ///< `<=`
    Greater,         ///< `>`
    GreaterEqual,    ///< `>=`
    Add,             ///< `+`
    Subtract,        ///< `-`
    Multiply,        ///< `*`
    Divide,          ///< `/`
    Remainder,       ///< `%`
    Power,           ///< `**`
    Default,         ///< `?|`
};

/// How the spaces around an operator are placed.
enum class OperatorSpacing : uint8_t
{
    Plain,        ///< In any other way.
    TouchesRight, ///< A `-` with a space only in front of it: `ls -la` could be a command.
};

/// An operator with two operands.
struct Binary
{
    BinaryOp op;                                      ///< The operator.
    OperatorSpacing spacing = OperatorSpacing::Plain; ///< How it is written.
    ExprPtr left;                                     ///< The left operand.
    ExprPtr right;                                    ///< The right operand.

    static constexpr auto Children = std::tuple { &Binary::left, &Binary::right };
};

/// A function and its arguments, `f x y`.
struct Call
{
    ExprPtr callee;                 ///< The function.
    std::vector<ExprPtr> arguments; ///< At least one.
    bool maybeCommand = false;      ///< Whether it could also be a command without its `&`, such as
                                    ///< `git status`. That depends on whether there is such a function.

    static constexpr auto Children = std::tuple { &Call::callee, &Call::arguments };
};

/// `base[index]`, without a space before the bracket.
struct Index
{
    ExprPtr base;  ///< The list.
    ExprPtr index; ///< The position.

    static constexpr auto Children = std::tuple { &Index::base, &Index::index };
};

/// What a field access does if there is no value.
enum class FieldAccess : uint8_t
{
    Direct,   ///< `x.name`
    Optional, ///< `x?.name`, which passes `None` on.
};

/// A field of a record, a position of a tuple, or a member of a module.
struct Field
{
    ExprPtr base;       ///< What it is read from.
    std::string name;   ///< The name, or the position in a tuple.
    FieldAccess access; ///< Whether it is `.` or `?.`.

    static constexpr auto Children = std::tuple { &Field::base };
};

/// What a `fun` is for.
enum class LambdaPurpose : uint8_t
{
    Program, ///< It is written in the program.
    Element, ///< It is the condition of an element, see liftConditions(). The parser never sets it.
};

/// `fun x y: type -> body`
struct Lambda
{
    std::vector<Parameter> parameters; ///< At least one.
    TypePtr type;                      ///< The type of the result; null if not written.
    Clauses clauses;                   ///< What its types ask for, see liftConditions(). It has no others.
    ExprPtr body;                      ///< The body.
    LambdaPurpose purpose {};          ///< What it is for.

    static constexpr auto Children =
        std::tuple { &Lambda::parameters, &Lambda::type, &Lambda::clauses, &Lambda::body };
};

/// `if condition then body`, or the same with `elif`.
struct Branch
{
    SourceRange range; ///< Where it stands, from the `if` or `elif` on.
    ExprPtr condition; ///< The condition.
    ExprPtr body;      ///< What it does.

    static constexpr auto Children = std::tuple { &Branch::condition, &Branch::body };
};

/// `if … then … elif … then … else …`
struct If
{
    std::vector<Branch> branches; ///< The `if` and each `elif`.
    ExprPtr otherwise;            ///< The body of `else`; null if there is none.

    static constexpr auto Children = std::tuple { &If::branches, &If::otherwise };
};

/// `match subject with | …`
struct Match
{
    ExprPtr subject;       ///< What is matched.
    std::vector<Arm> arms; ///< At least one.

    static constexpr auto Children = std::tuple { &Match::subject, &Match::arms };
};

/// `try body with | …`
struct TryWith
{
    ExprPtr body;          ///< What can fail.
    std::vector<Arm> arms; ///< At least one.

    static constexpr auto Children = std::tuple { &TryWith::body, &TryWith::arms };
};

/// `try body finally cleanup`
struct TryFinally
{
    ExprPtr body;    ///< What runs first.
    ExprPtr cleanup; ///< What runs in any case.

    static constexpr auto Children = std::tuple { &TryFinally::body, &TryFinally::cleanup };
};

/// `lazy body`
struct Lazy
{
    ExprPtr body; ///< What is computed when it is needed.

    static constexpr auto Children = std::tuple { &Lazy::body };
};

/// `seq { … }`
struct Seq
{
    ExprPtr body; ///< The Block between the braces.

    static constexpr auto Children = std::tuple { &Seq::body };
};

/// `let … in body`
struct LetIn
{
    StmtPtr definition; ///< The Let.
    ExprPtr body;       ///< Where its names are visible.

    static constexpr auto Children = std::tuple { &LetIn::definition, &LetIn::body };
};

/// How the extent of a block is given.
enum class BlockStyle : uint8_t
{
    Layout, ///< By indentation.
    Braces, ///< By `{` and `}`.
};

/// Several statements. A body that is a single expression without braces has no Block around it.
struct Block
{
    BlockStyle style;                ///< How its extent is given.
    std::vector<StmtPtr> statements; ///< At least one, except in `seq {}`.

    static constexpr auto Children = std::tuple { &Block::statements };
};

/// `unreachable`, for a place that the program never gets to.
struct Unreachable
{
};

/// Stands where an expression could not be read. The error has been reported.
struct ErrorExpr
{
};

/// An expression.
struct Expr
{
    /// All kinds of expressions.
    using Node = std::variant<NumberLit,
                              StringLit,
                              BoolLit,
                              UnitLit,
                              Name,
                              BuiltinName,
                              ValueParameter,
                              ValueFulfils,
                              Placeholder,
                              PlaceholderLambda,
                              Paren,
                              Tuple,
                              List,
                              Range,
                              Comprehension,
                              Record,
                              Update,
                              Interpolation,
                              Unary,
                              Binary,
                              Call,
                              Index,
                              Field,
                              Lambda,
                              If,
                              Match,
                              TryWith,
                              TryFinally,
                              Lazy,
                              Seq,
                              LetIn,
                              Block,
                              CommandExpr,
                              WordList,
                              Unreachable,
                              ErrorExpr>;

    NodeId id;         ///< Its number in the file.
    SourceRange range; ///< Where it stands, from its first to its last token.
    uint32_t height;   ///< The number of levels of the tree below and including it.
    Node node;         ///< What it is.
};

// }}}
// {{{ Statements

/// An expression as a statement.
struct ExprStmt
{
    ExprPtr expr; ///< The expression.

    static constexpr auto Children = std::tuple { &ExprStmt::expr };
};

/// What a definition is for.
enum class BindingPurpose : uint8_t
{
    Program,   ///< The program defines it.
    Condition, ///< It is the condition of a type, see liftConditions(). The parser never sets it.
    Value,     ///< It computes a value that a type depends on, likewise.
};

/// @return Whether a definition was made for a type, so its name is nowhere in the source.
[[nodiscard]] constexpr bool isOfType(BindingPurpose purpose) noexcept
{
    return purpose != BindingPurpose::Program;
}

/// One definition: a value, or a function if it has parameters.
struct Binding
{
    SourceRange range;                 ///< Where it stands, without the `let` or `and`.
    PatternPtr target;                 ///< What is defined; a NamePattern if there are parameters.
    std::vector<Parameter> parameters; ///< The parameters; empty for a value.
    TypePtr type;                      ///< The type of the value or result; null if not written.
    Clauses clauses;                   ///< The contract.
    ExprPtr body;                      ///< The value.
    SourceRange head {};               ///< The part in front of the clauses, with the type.
    SourceRange equals {};             ///< The `=`.
    BindingPurpose purpose {};         ///< What it is for.

    static constexpr auto Children = std::tuple {
        &Binding::target, &Binding::parameters, &Binding::type, &Binding::clauses, &Binding::body
    };
};

/// What may happen to a definition after it was made.
enum class LetKind : uint8_t
{
    Plain,   ///< `let`
    Mutable, ///< `let mut`: it can be assigned to.
    Use,     ///< `let use`: it is closed at the end of its scope.
    Manual,  ///< `let manual`: the program closes it.
};

/// Whether definitions can refer to themselves.
enum class Recursion : uint8_t
{
    None,      ///< `let`
    Recursive, ///< `let rec`
};

/// Where a definition can be seen.
enum class Visibility : uint8_t
{
    Plain,    ///< `let`: also in files that import this one.
    Private,  ///< `let private`: only in its module.
    Exported, ///< `let export`: also as an environment variable.
};

/// `let` with one definition, or several joined by `and`.
struct Let
{
    Visibility visibility;         ///< Where it can be seen.
    LetKind kind;                  ///< What may happen to it.
    Recursion recursion;           ///< Whether the definitions see themselves and each other.
    std::vector<Binding> bindings; ///< At least one.

    static constexpr auto Children = std::tuple { &Let::bindings };
};

/// `while condition do body`
struct While
{
    ExprPtr condition; ///< The condition.
    Clauses clauses;   ///< The invariants and the measure at the start of the body.
    ExprPtr body;      ///< The rest of the body.

    static constexpr auto Children = std::tuple { &While::condition, &While::clauses, &While::body };
};

/// `for pattern in source do body`
struct For
{
    PatternPtr pattern; ///< What each element is bound to.
    ExprPtr source;     ///< Where the elements come from.
    Clauses clauses;    ///< The invariants and the measure at the start of the body.
    ExprPtr body;       ///< The rest of the body.

    static constexpr auto Children = std::tuple { &For::pattern, &For::source, &For::clauses, &For::body };
};

/// `break`
struct Break
{
};

/// `continue`
struct Continue
{
};

/// What a `yield` adds to a sequence.
enum class YieldKind : uint8_t
{
    Element,  ///< `yield x`
    Sequence, ///< `yield! xs`, all elements of another sequence.
};

/// `yield value`
struct Yield
{
    YieldKind kind; ///< What it adds.
    ExprPtr value;  ///< The element or sequence.

    static constexpr auto Children = std::tuple { &Yield::value };
};

/// A name that a declaration introduces or refers to.
struct Identifier
{
    SourceRange range; ///< Where it stands.
    std::string name;  ///< The name; one of a module can have parts, as in `Tools.Text`.
};

/// `'a` or `'n: bigint` behind the name of a type.
struct TypeParameter
{
    SourceRange range; ///< Where it stands.
    std::string name;  ///< The name without the tick.
    TypePtr type;      ///< The type of a value parameter; null for a type variable.

    static constexpr auto Children = std::tuple { &TypeParameter::type };
};

/// `name: type`: a field of a record, or a part of what a case of a union holds.
struct FieldDecl
{
    SourceRange range; ///< Where it stands.
    std::string name;  ///< The name. In a union it can be empty, but not only for some parts of a case.
    TypePtr type;      ///< The type.
    /// The `mut` in front of a field of a record: it can be written.
    std::optional<SourceRange> changing;

    static constexpr auto Children = std::tuple { &FieldDecl::type };
};

/// `{ x: i64; y: i64 }`
struct RecordDecl
{
    std::vector<FieldDecl> fields; ///< At least one.

    static constexpr auto Children = std::tuple { &RecordDecl::fields };
};

/// `| Rect of width: f64 * height: f64`
struct CaseDecl
{
    SourceRange range;            ///< Where it stands, from the `|` on.
    Identifier name;              ///< Its name, which starts with a capital letter.
    std::vector<FieldDecl> parts; ///< What it holds; may be empty.

    static constexpr auto Children = std::tuple { &CaseDecl::parts };
};

/// `| Circle of f64 | Empty`
struct UnionDecl
{
    std::vector<CaseDecl> cases; ///< At least one.

    static constexpr auto Children = std::tuple { &UnionDecl::cases };
};

/// Another type, whose values fulfil the condition of the TypeDecl.
struct AliasDecl
{
    TypePtr type; ///< The other type, without the condition.

    static constexpr auto Children = std::tuple { &AliasDecl::type };
};

/// Where the condition of a type is.
enum class Lifting : uint8_t
{
    None, ///< In its declaration.
    Done, ///< In a function behind it, see liftConditions(). The parser never sets this.
};

/// `type Name<'a> = … where condition`
struct TypeDecl
{
    Identifier name;                                           ///< The name.
    std::vector<TypeParameter> parameters;                     ///< What stands between `<` and `>`.
    std::variant<RecordDecl, UnionDecl, AliasDecl> definition; ///< What it is.
    ExprPtr condition; ///< What holds for each value, called `self`; null if not written, except in an alias.
    Lifting lifting {}; ///< Where the condition is.
    /// The `gc` in front of it: its values can reach themselves, so a collector frees them.
    std::optional<SourceRange> collected;
    /// The `own` in front of it: each of its values has one owner.
    std::optional<SourceRange> owned;
    ExprPtr
        closing; ///< The name of the function behind `closed by`, which ends a value; null if not written.

    static constexpr auto Children =
        std::tuple { &TypeDecl::parameters, &TypeDecl::closing, &TypeDecl::definition, &TypeDecl::condition };
};

/// `module Name =` and definitions
struct ModuleDecl
{
    Identifier name; ///< The name.
    ExprPtr body;    ///< The Block with the definitions; of another kind only after an error.

    static constexpr auto Children = std::tuple { &ModuleDecl::body };
};

/// `import Name`
struct ImportStmt
{
    Identifier module; ///< The module.
};

/// `open Name` or `open Name with (a, b)`
struct OpenStmt
{
    Identifier module;             ///< The module.
    std::vector<Identifier> names; ///< What becomes visible; empty for everything.
};

/// What an accessor of a property does.
enum class AccessorKind : uint8_t
{
    Get, ///< Computes the value.
    Set, ///< Takes a new value.
};

/// `get () = …` or `set (v) = …`
struct Accessor
{
    AccessorKind kind; ///< What it does.
    Binding function;  ///< The function; its target is the word `get` or `set`. It has one parameter.

    static constexpr auto Children = std::tuple { &Accessor::function };
};

/// `let name with get () = … and set (v) = …`
struct PropertyDecl
{
    Visibility visibility;           ///< Where it can be seen.
    Identifier name;                 ///< The name.
    std::vector<Accessor> accessors; ///< One or both, as written.

    static constexpr auto Children = std::tuple { &PropertyDecl::accessors };
};

/// `assert condition`, which has to be proven.
struct Assert
{
    ExprPtr condition; ///< The condition.

    static constexpr auto Children = std::tuple { &Assert::condition };
};

/// `assume condition because "reason"`, which is not proven.
struct Assume
{
    ExprPtr condition; ///< The condition.
    ExprPtr reason;    ///< The StringLit behind `because`.

    static constexpr auto Children = std::tuple { &Assume::condition, &Assume::reason };
};

/// Stands where a statement could not be read. The error has been reported.
struct ErrorStmt
{
    /// What it seems to define. It is no error to use these names. In a block, it stands behind the statement
    /// with the error, also if there are none.
    std::vector<std::string> names;
};

/// A statement.
struct Stmt
{
    /// All kinds of statements.
    using Node = std::variant<ExprStmt,
                              Let,
                              PropertyDecl,
                              TypeDecl,
                              ModuleDecl,
                              ImportStmt,
                              OpenStmt,
                              While,
                              For,
                              Break,
                              Continue,
                              Yield,
                              Assert,
                              Assume,
                              ErrorStmt>;

    NodeId id;         ///< Its number in the file.
    SourceRange range; ///< Where it stands, from its first to its last token.
    uint32_t height;   ///< The number of levels of the tree below and including it.
    Node node;         ///< What it is.
};

// }}}
// {{{ Files

/// How a comment is written.
enum class CommentForm : uint8_t
{
    Line,  ///< `# text` or `// text`, up to the end of the line.
    Block, ///< `(* text *)`, also over several lines, and with others in it.
};

/// What stands on the lines of a comment besides it. Other comments do not count.
enum class CommentPlace : uint8_t
{
    OwnLine,    ///< Nothing.
    BehindCode, ///< Something in front of it, and maybe behind it too.
    BeforeCode, ///< Something behind it only.
};

/// A comment. No node of the tree has it.
struct Comment
{
    SourceRange range;     ///< Where it stands, with its `#`, `//` or `(*` and `*)`.
    CommentForm form {};   ///< How it is written.
    CommentPlace place {}; ///< Whether it has its lines for itself.
    std::string text;      ///< As written, with `#` and so on; line breaks are `\n`.
};

/// A member that makes the struct around it movable, but not copyable. A `std::vector<std::unique_ptr<…>>`
/// claims to be copyable although its elements are not. A `std::vector` of such structs believes that and
/// copies them when it grows, if moving them can throw, as with the maps of Microsoft's standard library.
struct MoveOnly
{
    MoveOnly() = default;
    MoveOnly(MoveOnly const&) = delete;
    MoveOnly(MoveOnly&&) noexcept = default;
    MoveOnly& operator=(MoveOnly const&) = delete;
    MoveOnly& operator=(MoveOnly&&) noexcept = default;
    ~MoveOnly() = default;
};

/// What a file says about its proof.
enum class ProofWish : uint8_t
{
    Required, ///< `requires proof`: it does not run without one.
    Waived,   ///< `without proof`: it runs without one, and its checks stop it if something is wrong.
};

/// The line about the proof of a file.
struct ProofLine
{
    SourceRange range; ///< Where it stands.
    ProofWish wish {}; ///< What it says.
    bool operator==(ProofLine const&) const = default;
};

/// A parsed file.
struct File
{
    std::string name;                ///< The name of the file.
    std::vector<StmtPtr> statements; ///< The statements at the top level.
    std::optional<EffectList> uses;  ///< The effects of the statements; none if not written.
    std::optional<ProofLine> proof;  ///< Its line `requires proof` or `without proof`; none if not written.
    uint32_t nodeCount;              ///< The number of nodes; every NodeId is below it.
    /// All comments, in the order of their places. In what the parser skips after an error, they are found as
    /// if there were only expressions, so a `#` in a word of a command can be taken for one.
    std::vector<Comment> comments;
    MoveOnly moveOnly {}; ///< Without it, File would seem to be copyable.
};

static_assert(!std::is_copy_constructible_v<File> && std::is_nothrow_move_constructible_v<File>);

// }}}
// {{{ Walking the tree

/// Calls a function for each node directly below a part of the tree, in source order.
/// @param part A node, one of the structs in its variant, a pointer to a node, or a vector of these.
/// @param visit Called with an Expr, Stmt, Pattern or TypeExpr.
template <typename Part, typename Visit>
void forEachChild(Part const& part, Visit const& visit);

namespace detail
{
    template <typename T>
    inline constexpr bool IsNode = std::is_same_v<T, Expr> || std::is_same_v<T, Stmt>
                                   || std::is_same_v<T, Pattern> || std::is_same_v<T, TypeExpr>;

    /// Visits what a member listed in `Children` holds.
    template <typename Visit>
    struct MemberVisitor
    {
        Visit const& visit;

        template <typename Node>
        void operator()(std::unique_ptr<Node> const& child) const
        {
            if (child)
                visit(*child);
        }

        template <typename Element>
        void operator()(std::vector<Element> const& elements) const
        {
            for (auto const& element: elements)
                (*this)(element);
        }

        template <typename Element>
        void operator()(std::optional<Element> const& element) const
        {
            if (element)
                (*this)(*element);
        }

        template <typename... Parts>
        void operator()(std::variant<Parts...> const& part) const
        {
            std::visit(*this, part);
        }

        template <typename Part>
            requires requires { Part::Children; }
        void operator()(Part const& part) const
        {
            forEachChild(part, visit);
        }
    };
} // namespace detail

template <typename Part, typename Visit>
void forEachChild(Part const& part, Visit const& visit)
{
    if constexpr (detail::IsNode<Part>)
        std::visit([&](auto const& node) { forEachChild(node, visit); }, part.node);
    else if constexpr (requires { Part::Children; })
        std::apply([&](auto... members) { (detail::MemberVisitor<Visit> { visit }(part.*members), ...); },
                   Part::Children);
}

/// @param part One of the structs in the variant of a node.
/// @return The height of the highest child, 0 if there is none.
template <typename Part>
[[nodiscard]] uint32_t heightBelow(Part const& part)
{
    auto height = uint32_t { 0 };
    forEachChild(part, [&](auto const& child) { height = std::max(height, child.height); });
    return height;
}

/// @param part One of the structs in the variant of a node.
/// @param otherwise What to return if there is no node below it.
/// @return The smallest id of the nodes below it.
template <typename Part>
[[nodiscard]] uint32_t firstIdBelow(Part const& part, uint32_t otherwise)
{
    auto first = otherwise;
    forEachChild(part, [&](auto const& child) {
        first = std::min({ first, static_cast<uint32_t>(child.id), firstIdBelow(child, otherwise) });
    });
    return first;
}

// }}}

} // namespace endo::frontend::syntax
