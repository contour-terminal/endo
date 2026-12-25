// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include <typedtree/Types.hpp>

/// @file Tree.hpp
/// The typed tree: the result of checking one `.endo` file. docs/internals/typed-tree.md says what every part
/// means; the names used here are those of its text form.
///
/// Expressions, patterns, marks and types live in tables of the tree and refer to each other by id. Nothing
/// owns another node, so a deep tree is destroyed without recursion.

namespace endo::typedtree
{

/// A place in the source. Lines and columns count from 1, columns in Unicode characters.
struct SourceRange
{
    uint32_t line {};      ///< The line of the first character.
    uint32_t column {};    ///< The column of the first character.
    uint32_t endLine {};   ///< The line of the last character.
    uint32_t endColumn {}; ///< One past the column of the last character.
    auto operator<=>(SourceRange const&) const = default;
};

/// Identifies an expression within its tree.
enum class ExprId : uint32_t
{
};
/// Identifies a pattern within its tree.
enum class PatternId : uint32_t
{
};
/// Identifies a local within a top-level function or `main`, including the lambdas inside.
enum class LocalId : uint32_t
{
};
/// Identifies a top-level function or value within its tree, in the order of declaration.
enum class BindingId : uint32_t
{
};
/// Identifies a type declaration of the file within its tree.
enum class TypeDeclId : uint32_t
{
};
/// Identifies a mark within its tree.
enum class MarkId : uint32_t
{
};
/// The number of a `tryWith`, unique within its function.
enum class TryId : uint32_t
{
};

/// What kind of file a tree was made from.
enum class FileKind : uint8_t
{
    Script,
    Module,
    Session,
};

/// What a mark asks to be proven, in the order in which a node lists its marks.
enum class MarkKind : uint8_t
{
    Overflow,
    DivisionByZero,
    Index,
    Narrowing,
    ShiftAmount,
    NegativeExponent,
    NotANumber, ///< A float that is none, as in infinity - infinity. No value of a program ever is one.
    Unreachable,
    // The clauses of the source. Such a mark stands on an `unreachable` that is reached if the condition is
    // false.
    Requires,
    Ensures,
    Invariant,
    Assert,
    Assume,
    Where, ///< The condition of a type, where a value of it is made.
    /// A `decreases`: the condition says that it is at least 0. A proof has to show that, and that it gets
    /// smaller with each round or call. Nothing is computed. Several in a row are one measure, of which the
    /// first that changes counts.
    Decreases,
    /// The condition of a type where a value is given. Whoever has made it has checked that, so nothing is
    /// computed, and nothing needs a proof.
    Known,
};

/// @return Whether a mark belongs to a clause.
[[nodiscard]] constexpr bool isOfClause(MarkKind kind) noexcept
{
    return kind >= MarkKind::Requires;
}

/// @param type The name of a type.
/// @return The name of the function that tells whether a value fulfils the condition of the type. No program
/// can write
///         it, since it has a space.
[[nodiscard]] std::string conditionName(std::string_view type);

/// @param variable The name of a `let mut` of a session.
/// @return What to give conditionName() for the condition in the type of that variable.
[[nodiscard]] std::string conditionOfVariable(std::string_view variable);

/// @param function The name of a function.
/// @param parameter The position of a parameter that is a function itself.
/// @return What to give conditionName() for the conditions in the type of that parameter, as in
///         `(f: (i: i64 where i > 0) -> i64)`: they are about what is given to it.
[[nodiscard]] std::string conditionOfParameter(std::string_view function, std::size_t parameter);

/// @param name The name of a function.
/// @return Whether it is such a function.
[[nodiscard]] bool isConditionName(std::string_view name);

/// @param kind A kind of mark.
/// @return Its name in the text form.
[[nodiscard]] std::string_view toString(MarkKind kind) noexcept;

/// @param kind A kind of mark.
/// @return What users read if its check fails, such as `division by zero`.
[[nodiscard]] std::string_view inWords(MarkKind kind) noexcept;

/// @return Whether the program computes the condition of a clause.
[[nodiscard]] constexpr bool isComputed(MarkKind kind) noexcept
{
    return kind != MarkKind::Decreases && kind != MarkKind::Known;
}

/// Whether the proof a mark asks for was found.
enum class MarkState : uint8_t
{
    Open,      ///< Not proven; the check stays.
    Proven,    ///< Proven; the check can be left out.
    KeepCheck, ///< Proven, but from something unproven; the check stays.
};

/// A place that needs a proof.
struct Mark
{
    MarkKind kind {};  ///< What is to be proven.
    SourceRange range; ///< The place of the expression that carries the mark.
};

/// The proof results of a tree. A mark that is not listed is Open.
using ProofTable = std::unordered_map<MarkId, MarkState>;

/// A restriction on the types a generic can stand for, in the order in which a generic lists them.
enum class Constraint : uint8_t
{
    Comparable,
    Ordered,
    FunctionFree,
};

/// The restrictions of one generic.
using Generic = std::vector<Constraint>;

/// A kind of clause whose run-time check is missing from the tree.
enum class ClauseKind : uint8_t
{
    Requires,
    Ensures,
    Where,
    Decreases,
    Invariant,
    Assert,
    Assume,
};

/// Refers to a local.
struct LocalRef
{
    LocalId local {}; ///< The local.
    auto operator<=>(LocalRef const&) const = default;
};

/// Refers to a top-level function or value of the same file.
struct TopLevelRef
{
    BindingId binding {}; ///< The binding.
    auto operator<=>(TopLevelRef const&) const = default;
};

/// Refers to a function or value of another module.
struct ImportRef
{
    std::string module; ///< The module.
    std::string name;   ///< The name in that module.
    auto operator<=>(ImportRef const&) const = default;
};

/// Refers to a function or value of the built-in catalogue.
struct BuiltinRef
{
    std::string name; ///< The name in the catalogue.
    auto operator<=>(BuiltinRef const&) const = default;
};

/// A known function or value.
using Target = std::variant<TopLevelRef, ImportRef, BuiltinRef>;

/// A known function or value from outside the file.
using ExternalRef = std::variant<ImportRef, BuiltinRef>;

/// A parameter of a function or lambda.
struct Param
{
    LocalId local {}; ///< The local that holds the argument.
    std::string name; ///< Its name.
    TypeId type {};   ///< Its type.
};

/// A local that is closed at the end of a block.
struct LocalCleanup
{
    LocalId local {}; ///< The local to close.
    Target close;     ///< The closing function of its type.
    /// A `bool` that can change, bound in front of it: the local is closed only if this is true at the end.
    std::optional<LocalId> when;
};

/// A top-level value that is closed when the program ends.
struct BindingCleanup
{
    BindingId binding {}; ///< The value to close.
    Target close;         ///< The closing function of its type.
    /// A `bool` that can change: the value is closed only if this is true at the end.
    std::optional<BindingId> when;
};

/// One arm of a `match` or `tryWith`.
struct Arm
{
    PatternId pattern {};        ///< What the arm matches.
    std::optional<ExprId> guard; ///< A further condition, if there is one.
    ExprId body {};              ///< The value of the arm.
};

/// How many children a node can have. The arms of `match` and `tryWith` do not count.
struct ChildCount
{
    static constexpr uint32_t Unlimited = std::numeric_limits<uint32_t>::max();
    uint32_t least {}; ///< The smallest number.
    uint32_t most {};  ///< The largest number, or Unlimited.
};

/// Describes one kind of expression or pattern.
struct NodeInfo
{
    std::string_view name; ///< The name in the text form.
    ChildCount children;   ///< How many children a node of the kind has.
};

/// An operator of `arith`.
enum class ArithOp : uint8_t
{
    Add,
    Sub,
    Mul,
    Div,
    Mod,
    Pow,
};

/// An operator of `compare`.
enum class CompareOp : uint8_t
{
    Eq,
    Ne,
    Lt,
    Le,
    Gt,
    Ge,
};

/// Whether something remains to be done in the function after a call.
enum class CallPosition : uint8_t
{
    Inner, ///< The function goes on after the call.
    Tail,  ///< The result of the call is the result of the function.
};

/// An integer literal.
struct IntExpr
{
    static constexpr NodeInfo Info { .name = "int", .children = { .least = 0, .most = 0 } };
    std::string value; ///< In decimal, with `-` if negative and without leading zeros. Can have any size.
};

/// A floating point literal.
struct FloatExpr
{
    static constexpr NodeInfo Info { .name = "float", .children = { .least = 0, .most = 0 } };
    double value {}; ///< The value; for the type `f32` one that an `f32` holds exactly.
};

/// A string literal.
struct StringExpr
{
    static constexpr NodeInfo Info { .name = "string", .children = { .least = 0, .most = 0 } };
    std::string value; ///< The value in UTF-8, without escapes.
};

/// `true` or `false`.
struct BoolExpr
{
    static constexpr NodeInfo Info { .name = "bool", .children = { .least = 0, .most = 0 } };
    bool value {}; ///< The value.
};

/// The value `()`.
struct UnitExpr
{
    static constexpr NodeInfo Info { .name = "unit", .children = { .least = 0, .most = 0 } };
};

/// The value of a local.
struct LocalExpr
{
    static constexpr NodeInfo Info { .name = "local", .children = { .least = 0, .most = 0 } };
    LocalId local {}; ///< The local.
};

/// The value of a top-level binding.
struct TopLevelExpr
{
    static constexpr NodeInfo Info { .name = "topLevel", .children = { .least = 0, .most = 0 } };
    TopLevelRef target;                ///< The binding.
    std::vector<TypeId> typeArguments; ///< One type for each of its generics.
};

/// The value of an imported function or value.
struct ImportExpr
{
    static constexpr NodeInfo Info { .name = "import", .children = { .least = 0, .most = 0 } };
    ImportRef target;                  ///< The function or value.
    std::vector<TypeId> typeArguments; ///< One type for each of its generics.
};

/// A built-in as a value.
struct BuiltinExpr
{
    static constexpr NodeInfo Info { .name = "builtin", .children = { .least = 0, .most = 0 } };
    BuiltinRef target;                 ///< The function or value.
    std::vector<TypeId> typeArguments; ///< One type for each of its generics.
};

/// A call of a known function with all its arguments, which are the children.
struct CallDirectExpr
{
    static constexpr NodeInfo Info {
        .name = "callDirect",
        .children = { .least = 0, .most = ChildCount::Unlimited },
    };
    Target target;                               ///< The function.
    std::vector<TypeId> typeArguments;           ///< One type for each of its generics.
    CallPosition position = CallPosition::Inner; ///< Whether it is a tail call.
};

/// A known function with fewer arguments than it has parameters. The arguments are the children.
struct PartialExpr
{
    static constexpr NodeInfo Info {
        .name = "partial",
        .children = { .least = 1, .most = ChildCount::Unlimited },
    };
    Target target;                     ///< The function.
    std::vector<TypeId> typeArguments; ///< One type for each of its generics.
};

/// A call of a function value. Children: the function, then the arguments.
struct CallIndirectExpr
{
    static constexpr NodeInfo Info {
        .name = "callIndirect",
        .children = { .least = 2, .most = ChildCount::Unlimited },
    };
    CallPosition position = CallPosition::Inner; ///< Whether it is a tail call.
};

/// A function value. Child: the body.
struct LambdaExpr
{
    static constexpr NodeInfo Info { .name = "lambda", .children = { .least = 1, .most = 1 } };
    std::vector<Param> params;          ///< Its parameters.
    std::vector<LocalId> captures;      ///< The locals from outside that the body uses.
    std::vector<ClauseKind> notChecked; ///< The clauses whose checks are missing.
};

/// The name of one lambda of a `letRec`.
struct RecName
{
    LocalId local {}; ///< The local bound to the lambda.
    std::string name; ///< Its name.
};

/// Lambdas that can use each other. Children: one lambda for each name.
struct LetRecExpr
{
    static constexpr NodeInfo Info {
        .name = "letRec",
        .children = { .least = 1, .most = ChildCount::Unlimited },
    };
    std::vector<RecName> names; ///< The names of the lambdas.
};

/// Arithmetic. Children: left, right.
struct ArithExpr
{
    static constexpr NodeInfo Info { .name = "arith", .children = { .least = 2, .most = 2 } };
    ArithOp op {}; ///< The operator.
};

/// The negated operand.
struct NegateExpr
{
    static constexpr NodeInfo Info { .name = "negate", .children = { .least = 1, .most = 1 } };
};

/// A comparison. Children: left, right.
struct CompareExpr
{
    static constexpr NodeInfo Info { .name = "compare", .children = { .least = 2, .most = 2 } };
    CompareOp op {}; ///< The operator.
};

/// Logical and. Children: left, right.
struct AndExpr
{
    static constexpr NodeInfo Info { .name = "and", .children = { .least = 2, .most = 2 } };
};

/// Logical or. Children: left, right.
struct OrExpr
{
    static constexpr NodeInfo Info { .name = "or", .children = { .least = 2, .most = 2 } };
};

/// Logical not.
struct NotExpr
{
    static constexpr NodeInfo Info { .name = "not", .children = { .least = 1, .most = 1 } };
};

/// A conversion of a number to the type of the node.
struct ConvertExpr
{
    static constexpr NodeInfo Info { .name = "convert", .children = { .least = 1, .most = 1 } };
};

/// An element of a list. Children: the list, the index.
struct IndexExpr
{
    static constexpr NodeInfo Info { .name = "index", .children = { .least = 2, .most = 2 } };
};

/// Statements, of which the last is the value.
struct BlockExpr
{
    static constexpr NodeInfo Info {
        .name = "block",
        .children = { .least = 1, .most = ChildCount::Unlimited },
    };
    std::vector<LocalCleanup> cleanup; ///< What to close at the end, in the order of binding.
};

/// Binds a local for the rest of the block. Child: the value.
struct LetExpr
{
    static constexpr NodeInfo Info { .name = "let", .children = { .least = 1, .most = 1 } };
    LocalId local {};       ///< The local.
    std::string name;       ///< Its name.
    bool isMutable = false; ///< Whether it can be assigned to.
};

/// Gives a top-level value its value, the child.
struct InitTopLevelExpr
{
    static constexpr NodeInfo Info { .name = "initTopLevel", .children = { .least = 1, .most = 1 } };
    BindingId binding {}; ///< The top-level value.
};

/// Assigns the child to something mutable.
struct AssignExpr
{
    static constexpr NodeInfo Info { .name = "assign", .children = { .least = 1, .most = 1 } };
    std::variant<LocalRef, TopLevelRef, ImportRef>
        target; ///< What is assigned to; an import only of a session.
};

/// Creates a `ref` with the child as content.
struct NewRefExpr
{
    static constexpr NodeInfo Info { .name = "newRef", .children = { .least = 1, .most = 1 } };
};

/// The content of a `ref`.
struct ReadRefExpr
{
    static constexpr NodeInfo Info { .name = "readRef", .children = { .least = 1, .most = 1 } };
};

/// Replaces the content of a `ref`. Children: the ref, the value.
struct WriteRefExpr
{
    static constexpr NodeInfo Info { .name = "writeRef", .children = { .least = 2, .most = 2 } };
};

/// A choice. Children: condition, then, else.
struct IfExpr
{
    static constexpr NodeInfo Info { .name = "if", .children = { .least = 3, .most = 3 } };
};

/// A choice by patterns. Child: the value matched.
struct MatchExpr
{
    static constexpr NodeInfo Info { .name = "match", .children = { .least = 1, .most = 1 } };
    std::vector<Arm> arms; ///< One or more arms.
};

/// A loop. Children: condition, body.
struct WhileExpr
{
    static constexpr NodeInfo Info { .name = "while", .children = { .least = 2, .most = 2 } };
};

/// A loop over a list. Children: the list, the body.
struct ForListExpr
{
    static constexpr NodeInfo Info { .name = "forList", .children = { .least = 2, .most = 2 } };
    LocalId local {}; ///< The local that holds the element.
    std::string name; ///< Its name.
};

/// A loop over numbers, including both ends. Children: start, step, end, body.
struct ForRangeExpr
{
    static constexpr NodeInfo Info { .name = "forRange", .children = { .least = 4, .most = 4 } };
    LocalId local {}; ///< The local that holds the number.
    std::string name; ///< Its name.
};

/// A loop over a sequence. Children: the sequence, the body.
struct ForSeqExpr
{
    static constexpr NodeInfo Info { .name = "forSeq", .children = { .least = 2, .most = 2 } };
    LocalId local {}; ///< The local that holds the element.
    std::string name; ///< Its name.
};

/// Leaves the innermost loop.
struct BreakExpr
{
    static constexpr NodeInfo Info { .name = "break", .children = { .least = 0, .most = 0 } };
};

/// Starts the next iteration of the innermost loop.
struct ContinueExpr
{
    static constexpr NodeInfo Info { .name = "continue", .children = { .least = 0, .most = 0 } };
};

/// Builds a tuple of the children.
struct TupleExpr
{
    static constexpr NodeInfo Info {
        .name = "tuple",
        .children = { .least = 2, .most = ChildCount::Unlimited },
    };
};

/// Builds a list of the children.
struct ListExpr
{
    static constexpr NodeInfo Info {
        .name = "list",
        .children = { .least = 0, .most = ChildCount::Unlimited },
    };
};

/// Builds a record. Children: one value for each field.
struct RecordExpr
{
    static constexpr NodeInfo Info {
        .name = "record",
        .children = { .least = 0, .most = ChildCount::Unlimited },
    };
    std::vector<std::string> fields; ///< The names of the fields, in the order written.
};

/// Copies a record with some fields changed. Children: the record, then one value for each field.
struct UpdateRecordExpr
{
    static constexpr NodeInfo Info {
        .name = "updateRecord",
        .children = { .least = 1, .most = ChildCount::Unlimited },
    };
    std::vector<std::string> fields; ///< The names of the changed fields, in the order written.
};

/// Builds a union case, `Some`, `None`, `Ok`, `Error` or `::`. Children: its fields.
struct CaseExpr
{
    static constexpr NodeInfo Info {
        .name = "case",
        .children = { .least = 0, .most = ChildCount::Unlimited },
    };
    std::string name; ///< The case.
};

/// A field of a record or union value, the child.
struct FieldExpr
{
    static constexpr NodeInfo Info { .name = "field", .children = { .least = 1, .most = 1 } };
    std::string name; ///< The field.
};

/// A value computed when first forced. Child: the body.
struct LazyExpr
{
    static constexpr NodeInfo Info { .name = "lazy", .children = { .least = 1, .most = 1 } };
    std::vector<LocalId> captures; ///< The locals from outside that the body uses.
};

/// A sequence computed when asked for. Child: the body.
struct SeqExpr
{
    static constexpr NodeInfo Info { .name = "seq", .children = { .least = 1, .most = 1 } };
    std::vector<LocalId> captures; ///< The locals from outside that the body uses.
};

/// Gives the child as the next element of the sequence.
struct YieldExpr
{
    static constexpr NodeInfo Info { .name = "yield", .children = { .least = 1, .most = 1 } };
};

/// Gives all elements of the child, a sequence or list.
struct YieldAllExpr
{
    static constexpr NodeInfo Info { .name = "yieldAll", .children = { .least = 1, .most = 1 } };
};

/// Handles the early exits of its body, the child.
struct TryWithExpr
{
    static constexpr NodeInfo Info { .name = "tryWith", .children = { .least = 1, .most = 1 } };
    TryId number {};       ///< The number by which `exitWith` refers to it.
    TypeId catches {};     ///< The `option` or `result` type of the values it catches.
    std::vector<Arm> arms; ///< One or more handlers.
};

/// Runs its second child after its first, however that ends. Children: body, finally.
struct TryFinallyExpr
{
    static constexpr NodeInfo Info { .name = "tryFinally", .children = { .least = 2, .most = 2 } };
};

/// Leaves with the child, an `Error` or `None`.
struct ExitWithExpr
{
    static constexpr NodeInfo Info { .name = "exitWith", .children = { .least = 1, .most = 1 } };
    std::optional<TryId> target; ///< The `tryWith` to go to; empty to leave the function.
};

/// A place that must not be reached: written so, or behind the condition of a clause. The kind of its one
/// mark tells which.
struct UnreachableExpr
{
    static constexpr NodeInfo Info { .name = "unreachable", .children = { .least = 0, .most = 0 } };
};

/// Where the output of the last stage of a `command` goes.
enum class CommandMode : uint8_t
{
    Print,   ///< To the standard output of Endo.
    Capture, ///< Into the result.
};

/// What a redirect changes.
enum class RedirectKind : uint8_t
{
    Input,          ///< The stage reads from the file.
    Output,         ///< The output goes into the file, which is emptied first.
    AppendOutput,   ///< The output goes to the end of the file.
    Errors,         ///< The errors go into the file, which is emptied first.
    AppendErrors,   ///< The errors go to the end of the file.
    ErrorsToOutput, ///< The errors go to where the output goes at this point. Has no target.
    OutputToErrors, ///< The output goes to where the errors go at this point. Has no target; only in
                    ///< sessions.
};

/// @param kind A kind of redirect.
/// @return Whether it goes to or comes from a file.
[[nodiscard]] constexpr bool hasTarget(RedirectKind kind) noexcept
{
    return kind != RedirectKind::ErrorsToOutput && kind != RedirectKind::OutputToErrors;
}

/// Whether a program waits for its `command`.
enum class CommandPlacement : uint8_t
{
    Foreground, ///< It does.
    Background, ///< It goes on, and the stages become a job of the shell. Only in the `main` of a session.
};

/// A variable for the external programs of a `command`.
struct CommandVariable
{
    std::string name;  ///< Its name.
    SourceRange range; ///< Where it stands in the source.
    ExprId value {};   ///< Its value, a `str`.
};

/// What the first stage of a `command` reads.
struct CommandInput
{
    SourceRange range; ///< Where the function stage that computes it, or the here operator and its word,
                       ///< stand in the source.
    ExprId text {};    ///< The text, a `str`.
};

/// A stage that runs a program in a process of its own.
struct ExternalProgram
{
    ExprId name {}; ///< Its file name or path, a `str`.
};

/// A stage that runs a command of the built-in catalogue.
struct BuiltinCommand
{
    std::string name; ///< Its name in the catalogue.
};

/// Marks an argument as a file name pattern.
struct CommandPattern
{
    SourceRange range; ///< Where it stands in the source.
};

/// What a stage gets as arguments from one expression.
struct CommandArgument
{
    ExprId value {}; ///< A `str` or a `list<str>`; for a pattern its text, a `str`.
    std::optional<CommandPattern>
        pattern; ///< Set if each file that matches the text is an argument, not the text itself.
};

/// Changes where a stage reads from or writes to.
struct Redirect
{
    RedirectKind kind {};         ///< What it changes.
    SourceRange range;            ///< Where it stands in the source.
    std::optional<ExprId> target; ///< The name of the file, a `str`; empty where hasTarget() is false.
};

/// One of the programs and built-in commands that a `command` connects.
struct CommandStage
{
    std::variant<ExternalProgram, BuiltinCommand> runs; ///< What it runs.
    SourceRange range;                                  ///< Where it stands in the source.
    std::vector<CommandArgument> arguments;             ///< The arguments in order.
    std::vector<Redirect> redirects;                    ///< Applied in this order.
};

/// Runs programs and built-in commands connected by pipes, and waits for them. Has no children: the
/// expressions in its parts are its operands, see operandsOf().
struct CommandExpr
{
    static constexpr NodeInfo Info { .name = "command", .children = { .least = 0, .most = 0 } };
    CommandMode mode {};                    ///< Where the output goes.
    CommandPlacement placement {};          ///< Whether the program waits for it.
    std::vector<CommandVariable> variables; ///< The variables, in the order written.
    std::optional<CommandInput> input;      ///< What the first stage reads, if not the standard input.
    std::vector<CommandStage> stages;       ///< One or more stages.
};

/// What an expression is, with what it needs besides its children.
using ExprKind = std::variant<IntExpr,
                              FloatExpr,
                              StringExpr,
                              BoolExpr,
                              UnitExpr,
                              LocalExpr,
                              TopLevelExpr,
                              ImportExpr,
                              BuiltinExpr,
                              CallDirectExpr,
                              PartialExpr,
                              CallIndirectExpr,
                              LambdaExpr,
                              LetRecExpr,
                              ArithExpr,
                              NegateExpr,
                              CompareExpr,
                              AndExpr,
                              OrExpr,
                              NotExpr,
                              ConvertExpr,
                              IndexExpr,
                              BlockExpr,
                              LetExpr,
                              InitTopLevelExpr,
                              AssignExpr,
                              NewRefExpr,
                              ReadRefExpr,
                              WriteRefExpr,
                              IfExpr,
                              MatchExpr,
                              WhileExpr,
                              ForListExpr,
                              ForRangeExpr,
                              ForSeqExpr,
                              BreakExpr,
                              ContinueExpr,
                              TupleExpr,
                              ListExpr,
                              RecordExpr,
                              UpdateRecordExpr,
                              CaseExpr,
                              FieldExpr,
                              LazyExpr,
                              SeqExpr,
                              YieldExpr,
                              YieldAllExpr,
                              TryWithExpr,
                              TryFinallyExpr,
                              ExitWithExpr,
                              UnreachableExpr,
                              CommandExpr>;

/// An expression.
struct Expr
{
    ExprKind kind;     ///< What it is.
    TypeId type {};    ///< Its type.
    SourceRange range; ///< Where it stands in the source.
    /// Its children in order, without the guards and bodies of arms and the operands of a `command`.
    std::vector<ExprId> children;
    std::vector<MarkId> marks; ///< Its marks, in the order of MarkKind.
};

/// Matches anything.
struct WildcardPattern
{
    static constexpr NodeInfo Info { .name = "wildcard", .children = { .least = 0, .most = 0 } };
};

/// Matches anything and binds it.
struct BindPattern
{
    static constexpr NodeInfo Info { .name = "bind", .children = { .least = 0, .most = 0 } };
    LocalId local {}; ///< The local bound.
    std::string name; ///< Its name.
};

/// Matches an equal value.
struct LiteralPattern
{
    static constexpr NodeInfo Info { .name = "literal", .children = { .least = 0, .most = 0 } };
    std::variant<IntExpr, FloatExpr, StringExpr, BoolExpr, UnitExpr> value; ///< The value.
};

/// Matches a tuple. Children: one for each element.
struct TuplePattern
{
    static constexpr NodeInfo Info {
        .name = "tuple",
        .children = { .least = 2, .most = ChildCount::Unlimited },
    };
};

/// Matches a list with exactly as many elements as there are children.
struct ListPattern
{
    static constexpr NodeInfo Info {
        .name = "list",
        .children = { .least = 0, .most = ChildCount::Unlimited },
    };
};

/// Matches a list that is not empty. Children: head, tail.
struct ConsPattern
{
    static constexpr NodeInfo Info { .name = "cons", .children = { .least = 2, .most = 2 } };
};

/// Matches a record. Children: one for each field listed.
struct RecordPattern
{
    static constexpr NodeInfo Info {
        .name = "record",
        .children = { .least = 0, .most = ChildCount::Unlimited },
    };
    std::vector<std::string> fields; ///< The names of the fields looked at.
};

/// Matches a union case, `Some`, `None`, `Ok` or `Error`. Children: one for each field of the case.
struct CasePattern
{
    static constexpr NodeInfo Info {
        .name = "case",
        .children = { .least = 0, .most = ChildCount::Unlimited },
    };
    std::string name; ///< The case.
};

/// Matches what one of its children matches.
struct OrPattern
{
    static constexpr NodeInfo Info {
        .name = "or",
        .children = { .least = 2, .most = ChildCount::Unlimited },
    };
};

/// Matches what its child matches and binds the whole value.
struct AsPattern
{
    static constexpr NodeInfo Info { .name = "as", .children = { .least = 1, .most = 1 } };
    LocalId local {}; ///< The local bound.
    std::string name; ///< Its name.
};

/// What a pattern is, with what it needs besides its children.
using PatternKind = std::variant<WildcardPattern,
                                 BindPattern,
                                 LiteralPattern,
                                 TuplePattern,
                                 ListPattern,
                                 ConsPattern,
                                 RecordPattern,
                                 CasePattern,
                                 OrPattern,
                                 AsPattern>;

/// A pattern.
struct Pattern
{
    PatternKind kind;                ///< What it is.
    TypeId type {};                  ///< The type of the values it is matched with.
    SourceRange range;               ///< Where it stands in the source.
    std::vector<PatternId> children; ///< Its children in order.
};

/// Describes the kind of an expression.
/// @param kind The kind, with or without a meaningful payload.
/// @return Its name and number of children.
[[nodiscard]] NodeInfo const& nodeInfo(ExprKind const& kind) noexcept;

/// Describes the kind of a pattern.
/// @param kind The kind, with or without a meaningful payload.
/// @return Its name and number of children.
[[nodiscard]] NodeInfo const& nodeInfo(PatternKind const& kind) noexcept;

/// The arms of a `match` or `tryWith`.
/// @param expr Any expression.
/// @return Its arms; empty for other kinds.
[[nodiscard]] std::span<Arm const> armsOf(Expr const& expr) noexcept;

/// The expressions in the parts of a `command`: the values of its variables, its input, and for each stage
/// the name of the program, the arguments and the targets of the redirects.
/// @param command The command.
/// @return The expressions, in the order in which they are evaluated.
[[nodiscard]] std::vector<ExprId> operandsOf(CommandExpr const& command);

/// The part of a binding that only functions have.
struct Function
{
    std::vector<Param> params;          ///< One or more parameters; their number is the arity.
    ExprId body {};                     ///< The body.
    std::vector<LocalId> captures;      ///< Always empty: a top-level function captures nothing.
    std::vector<ClauseKind> notChecked; ///< The clauses whose checks are missing.
    std::optional<BindingId> group;     ///< The first function of its recursive group of two or more.
};

/// The part of a binding that only values have. The value is the child of the `initTopLevel` in `main`.
struct Value
{
};

/// A top-level function or value.
struct Binding
{
    std::string name;                         ///< Its name.
    TypeId type {};                           ///< Its type; curried for a function.
    std::vector<Generic> generics;            ///< Its generics.
    bool isMutable = false;                   ///< Whether it can be assigned to; only values can.
    bool outlivesCommand = false;             ///< Whether later sessions can use it. Only in a session.
    bool isPrivate = false;                   ///< Whether other modules cannot use it.
    std::variant<Value, Function> definition; ///< What it is.
};

/// A field of a record or of a union case.
struct Field
{
    std::string name; ///< Its name; empty for an unnamed field of a case.
    TypeId type {};   ///< Its type.
};

/// A case of a union.
struct UnionCase
{
    std::string name;          ///< Its name.
    std::vector<Field> fields; ///< Its fields.
};

/// The parts of a record type.
struct RecordDecl
{
    std::vector<Field> fields; ///< The fields in the order of declaration.
};

/// The parts of a union type.
struct UnionDecl
{
    std::vector<UnionCase> cases; ///< The cases in the order of declaration.
};

/// A type without visible parts, such as the built-in `FileHandle`.
struct OpaqueDecl
{
};

/// The declaration of a named type.
struct TypeDecl
{
    std::string module;             ///< The declaring module, `builtin`, a session, or empty for a script.
    std::string name;               ///< The name of the type.
    uint32_t parameters = 0;        ///< The number of type parameters.
    std::optional<Target> closedBy; ///< The closing function of a disposable type.
    std::variant<RecordDecl, UnionDecl, OpaqueDecl> definition; ///< Its parts.
};

/// An imported or built-in function or value that the file uses.
struct UsedFunction
{
    ExternalRef target;            ///< Which one.
    TypeId type {};                ///< Its type; curried for a function.
    uint32_t arity = 0;            ///< The number of parameters; 0 for a value.
    std::vector<Generic> generics; ///< Its generics.
    std::vector<MarkKind> marks;   ///< The marks that a call of it carries.
    bool isMutable = false;        ///< Whether it can be assigned to; only values of a session can.
};

/// An imported or built-in type that the file uses.
using UsedType = TypeDecl;

/// The top-level statements of a file.
struct Main
{
    std::vector<ExprId> statements;      ///< The statements in order.
    std::vector<ClauseKind> notChecked;  ///< The clauses whose checks are missing.
    std::vector<BindingCleanup> cleanup; ///< What to close at the end, in the order of binding.
};

/// The typed tree of one file. It owns all its nodes.
class Tree
{
  public:
    /// Creates a tree without content.
    /// @param fileName The name of the file.
    /// @param kind The kind of the file.
    /// @param sessionName The name of a session, for which isSessionName() is true; else empty.
    /// @param moduleName The name by which the whole program knows a module, if that is not the one of its
    ///                   file; else empty.
    Tree(std::string fileName, FileKind kind, std::string sessionName = {}, std::string moduleName = {});

    Tree(Tree const&) = delete;
    Tree& operator=(Tree const&) = delete;
    Tree(Tree&&) = default;
    Tree& operator=(Tree&&) = default;
    ~Tree() = default;

    /// Adds an expression. It belongs to the tree once a parent, a function or `main` refers to it.
    ExprId addExpr(Expr expr);
    /// Adds a pattern. It belongs to the tree once a parent or an arm refers to it.
    PatternId addPattern(Pattern pattern);
    /// Adds a mark.
    MarkId addMark(Mark mark);
    /// Numbers the marks anew, see numberMarks().
    /// @param order Marks for which contains() is true, each at most once. The first one gets the id 0, and
    /// so
    ///              on. All others are dropped, also from the expressions that have them.
    void reorderMarks(std::span<MarkId const> order);
    /// Declares a top-level function or value. The ids are consecutive and start at 0.
    /// @param binding The function or value.
    /// @return Its id, which is the one that nextBindingId() gave before.
    BindingId addBinding(Binding binding);
    /// Tells the id of a binding before it is added, so that the body of a recursive function can refer to
    /// it. The later functions of its group have the ids after it.
    /// @return The id that the next addBinding() returns.
    [[nodiscard]] BindingId nextBindingId() const noexcept;
    /// Declares a type of the file.
    TypeDeclId addTypeDecl(TypeDecl decl);
    /// Lists an imported module. Called once for each `import` line, in their order.
    void useModule(std::string module);
    /// Lists an imported or built-in function or value.
    void useFunction(UsedFunction function);
    /// Lists an imported or built-in type.
    void useType(UsedType type);
    /// Lists a built-in command. Not needed for the functions of the catalogue, which useFunction() lists.
    /// @param name Its name in the catalogue.
    void useCommand(std::string name);
    /// Sets the top-level statements.
    void setMain(Main main);

    /// @return The types of the tree.
    [[nodiscard]] TypeTable& types() noexcept { return _types; }

    /// @return The types of the tree.
    [[nodiscard]] TypeTable const& types() const noexcept { return _types; }

    /// @param id An expression for which contains() is true.
    [[nodiscard]] Expr const& expr(ExprId id) const;
    /// @param id A pattern for which contains() is true.
    [[nodiscard]] Pattern const& pattern(PatternId id) const;
    /// @param id A mark for which contains() is true.
    [[nodiscard]] Mark const& mark(MarkId id) const;
    /// @param id A binding for which contains() is true.
    [[nodiscard]] Binding const& binding(BindingId id) const;

    /// @return Whether the tree has an expression with that id.
    [[nodiscard]] bool contains(ExprId id) const noexcept;
    /// @return Whether the tree has a pattern with that id.
    [[nodiscard]] bool contains(PatternId id) const noexcept;
    /// @return Whether the tree has a mark with that id.
    [[nodiscard]] bool contains(MarkId id) const noexcept;
    /// @return Whether the tree has a binding with that id.
    [[nodiscard]] bool contains(BindingId id) const noexcept;

    /// @return All marks; the id of a mark is its position.
    [[nodiscard]] std::span<Mark const> marks() const noexcept { return _marks; }

    /// @return All functions and values; the id of a binding is its position.
    [[nodiscard]] std::span<Binding const> bindings() const noexcept { return _bindings; }

    /// @return The types declared in the file; the id of a declaration is its position.
    [[nodiscard]] std::span<TypeDecl const> typeDecls() const noexcept { return _typeDecls; }

    /// @return The imported modules, one for each `import` line.
    [[nodiscard]] std::span<std::string const> usedModules() const noexcept { return _usedModules; }

    /// @return The imported and built-in functions and values used.
    [[nodiscard]] std::span<UsedFunction const> usedFunctions() const noexcept { return _usedFunctions; }

    /// @return The imported and built-in types used.
    [[nodiscard]] std::span<UsedType const> usedTypes() const noexcept { return _usedTypes; }

    /// @return The built-in commands used.
    [[nodiscard]] std::span<std::string const> usedCommands() const noexcept { return _usedCommands; }

    /// @return The top-level statements.
    [[nodiscard]] Main const& main() const noexcept { return _main; }

    /// @return The name of the file.
    [[nodiscard]] std::string const& fileName() const noexcept { return _fileName; }

    /// @return The kind of the file.
    [[nodiscard]] FileKind kind() const noexcept { return _kind; }

    /// @return The name of the session; empty for every other kind.
    [[nodiscard]] std::string const& sessionName() const noexcept { return _sessionName; }

    /// @return The module of the types that the file declares, and the name that others import it by: for a
    ///         module the name that the constructor got, or else the file name without directories and
    ///         `.endo`; for a session its name, else nothing.
    ///         Valid as long as the tree.
    [[nodiscard]] std::string_view moduleName() const noexcept;

    /// Finds an imported or built-in function or value.
    /// @param target What to look for; a top-level binding is never found.
    /// @return Its first entry, or null if it is not listed. Valid until the next useFunction().
    [[nodiscard]] UsedFunction const* findUsedFunction(Target const& target) const;

    /// Finds the declaration of a type, among those of the file and those used.
    /// @param module The module of the type.
    /// @param name The name of the type.
    /// @return Its first declaration, or null. Valid until the next addTypeDecl() or useType().
    [[nodiscard]] TypeDecl const* findTypeDecl(std::string const& module, std::string const& name) const;

  private:
    /// Where a type declaration is kept.
    enum class DeclOrigin : uint8_t
    {
        Declared,
        Used,
    };

    std::string _fileName;
    FileKind _kind;
    std::string _sessionName;
    std::string _moduleName; ///< Empty if it is that of the file, and for every other kind.
    TypeTable _types;
    std::vector<Expr> _exprs;
    std::vector<Pattern> _patterns;
    std::vector<Mark> _marks;
    std::vector<Binding> _bindings;
    std::vector<TypeDecl> _typeDecls;
    std::vector<std::string> _usedModules;
    std::vector<UsedFunction> _usedFunctions;
    std::vector<UsedType> _usedTypes;
    std::vector<std::string> _usedCommands;
    Main _main;
    std::map<Target, std::size_t> _functionIndex;
    std::map<std::pair<std::string, std::string>, std::pair<DeclOrigin, std::size_t>> _typeIndex;
};

/// Converts a reference to something outside the file into the general form.
/// @param reference The reference.
/// @return The same target.
[[nodiscard]] Target toTarget(ExternalRef const& reference);

/// @param module What an import or a type says as its module.
/// @return Whether that is the name of a session: `session:` and more. No module has such a name.
[[nodiscard]] bool isSessionName(std::string_view module) noexcept;

/// @param builtin The name of a built-in function or value.
/// @return Whether it belongs to the prompt: only the checker writes it, and only into sessions.
[[nodiscard]] bool isPromptBuiltin(std::string_view builtin) noexcept;

/// @param command The name of a built-in command.
/// @return Whether it belongs to the prompt, so that only sessions can run it.
[[nodiscard]] bool isPromptCommand(std::string_view command) noexcept;

/// Lists what others can import the top-level bindings of a tree as.
///
/// A module exports the bindings that are not private, by their names. A session exports those of them that
/// outlive it. If several have the name `x`, they are `x`, `x:2`, `x:3` and so on.
/// @param tree The tree.
/// @return For each binding its name; nothing for one that is not exported.
[[nodiscard]] std::vector<std::optional<std::string>> exportNamesOf(Tree const& tree);

} // namespace endo::typedtree
