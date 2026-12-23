// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/BuiltinSchemes.hpp>
#include <frontend/check/NotSupported.hpp>
#include <frontend/check/Resolver.hpp>
#include <frontend/check/TypeErrors.hpp>
#include <frontend/check/Unifier.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

/// The types in a file, as the Inferrer leaves them. writeTypes() makes a TypedFile of it.
struct InferredTypes
{
    /// The type of each expression and pattern, by NodeId; none for other nodes and what was not looked at.
    std::vector<std::optional<TermId>> typeOf;
    /// What the variables stand for at each use of something generic.
    std::unordered_map<syntax::NodeId, std::vector<TermId>> typeArguments;
    /// The type of each name that a definition gives, by the node of its NamePattern.
    std::unordered_map<syntax::NodeId, InferredScheme> definitions;
    /// The type variables whose definition has an error, so that it is no further one that they are not
    /// known.
    std::unordered_set<TermId> reported;
};

/// Finds out the types in a file, one definition after the other.
///
/// Every expression is visited once, with the type that is expected of it. That type can be unknown; then the
/// visit makes it known. The parts of a file are in several source files: InferrerDefinition.cpp has
/// definitions, patterns and types as written, InferrerStatement.cpp statements, InferrerExpr.cpp
/// expressions, and InferrerOperator.cpp operators.
class Inferrer
{
  public:
    /// @param file The file.
    /// @param catalogue The built-in names.
    /// @param unifier Receives the types.
    /// @param errors Receives the errors.
    Inferrer(ResolvedFile const& file, Catalogue const& catalogue, Unifier& unifier, TypeErrors& errors);

    /// @return The types of the whole file.
    [[nodiscard]] InferredTypes run() &&;

  private:
    // {{{ Names

    /// Whether a name can be assigned to.
    enum class Mutability : uint8_t
    {
        Fixed,   ///< `let`, parameters and other patterns
        Mutable, ///< `let mut`
    };

    /// What is known about a name of the file.
    struct Definition
    {
        InferredScheme scheme;                  ///< Its type.
        Mutability mutability {};               ///< Whether it can be assigned to.
        std::optional<uint32_t> fixedArguments; ///< For a variadic function, the parameters before the list.
        std::optional<syntax::NodeId> open;     ///< In its own recursive group: the node that defines it.
    };

    using Locals = std::unordered_map<typedtree::LocalId, Definition>;

    /// A use of a recursive definition in its own group, where its type is not final. It has the type of the
    /// definition itself.
    struct OpenUse
    {
        syntax::NodeId node;       ///< The use.
        syntax::NodeId definition; ///< The NamePattern of the definition.
    };

    void define(syntax::NodeId pattern, Definition definition);
    [[nodiscard]] Definition const* definitionOf(Target const& target) const;
    [[nodiscard]] Target const* targetOf(syntax::NodeId node) const;
    /// Gives an expression the type of what its name refers to.
    void use(syntax::Expr const& expr, TermId expected);
    /// @return The type of what a target refers to; null after an error, which has been reported.
    [[nodiscard]] InferredScheme const* schemeOf(syntax::Expr const& expr, Target const& target);
    [[nodiscard]] InferredScheme const* schemeOfType(syntax::Expr const& expr, TypeRef const& type);

    // }}}
    // {{{ Helpers

    [[nodiscard]] TermId fresh() { return _unifier.variable(_level); }

    [[nodiscard]] TermId freshNumber(NumberMask numbers) { return _unifier.variable(_level, numbers); }

    [[nodiscard]] TermId primitive(typedtree::Primitive type) const { return _unifier.primitive(type); }

    /// Tries to make use of what is expected. That it does not fit is reported later, by give().
    void expect(TermId expected, TermId actual) { std::ignore = _unifier.unify(expected, actual); }

    /// Makes the type of an expression the expected one, or reports that it is another one.
    void give(syntax::Expr const& expr, TermId expected, TermId actual);
    /// Marks an expression as wrong, after an error.
    void giveUp(syntax::Expr const& expr, TermId expected);
    void notSupported(SourceRange range, std::string_view what);
    /// Adds a limit to the type of an expression, or reports that it does not meet it.
    void limit(syntax::Expr const& expr, TermId type, TypeLimit limit);

    /// Runs a function one level deeper. The numbers that are open after that take their default.
    void deeper(std::function<void()> const& body);

    // }}}
    // {{{ Definitions

    /// The types that the head of a definition gives.
    struct Head
    {
        std::vector<TermId> parameters;         ///< One for each parameter.
        TermId result {};                       ///< The type of the body.
        TermId type {};                         ///< The type of the whole.
        std::optional<uint32_t> fixedArguments; ///< See Definition::fixedArguments.
        std::optional<Locals> locals;           ///< Those of a function at the top level, which has its own.
    };

    /// Takes the types from the head of a definition and defines its parameters.
    [[nodiscard]] Head headOf(syntax::Binding const& binding);
    /// Enters or leaves the part of the program where the parameters of a definition are known.
    void swapLocals(Head& head);
    void inferBody(syntax::Binding const& binding, Head& head);
    /// Defines the names of a definition, with their final types.
    void finish(syntax::Let const& let, syntax::Binding const& binding, Head const& head);
    void finishGeneric(syntax::Pattern const& pattern, Head const& head);
    void finishValue(syntax::Let const& let, syntax::Pattern const& pattern, TermId type);
    [[nodiscard]] TermId parameterType(syntax::Parameter const& parameter);
    void checkClauses(syntax::Clauses const& clauses, std::optional<TermId> result);
    /// Checks a condition in which one more name is known.
    void checkCondition(syntax::Expr const& condition, std::string const& name, TermId type);

    // }}}
    // {{{ Patterns

    /// Gives a pattern its type, and defines its names.
    void bind(syntax::Pattern const& pattern, TermId type, Mutability mutability = Mutability::Fixed);
    void visit(syntax::Pattern const& pattern, syntax::WildcardPattern const& node, TermId type, Mutability);
    void visit(syntax::Pattern const& pattern, syntax::NamePattern const& node, TermId type, Mutability);
    void visit(syntax::Pattern const& pattern, syntax::LiteralPattern const& node, TermId type, Mutability);
    void visit(syntax::Pattern const& pattern, syntax::TuplePattern const& node, TermId type, Mutability);
    void visit(syntax::Pattern const& pattern, syntax::ErrorPattern const& node, TermId type, Mutability);

    template <NotSupported Node>
    void visit(syntax::Pattern const& pattern, Node const& /*node*/, TermId type, Mutability /*mutability*/)
    {
        notSupported(pattern.range, NotSupportedName<Node>);
        _unifier.giveUp(type);
    }

    // }}}
    // {{{ Types as written

    [[nodiscard]] TermId typeFrom(syntax::TypeExpr const& type);
    [[nodiscard]] TermId typeOr(syntax::TypePtr const& type, TermId otherwise);
    [[nodiscard]] TermId visit(syntax::TypeExpr const& type, syntax::NamedType const& node);
    [[nodiscard]] TermId visit(syntax::TypeExpr const& type, syntax::TickType const& node);
    [[nodiscard]] TermId visit(syntax::TypeExpr const& type, syntax::UnitType const& node);
    [[nodiscard]] TermId visit(syntax::TypeExpr const& type, syntax::TupleType const& node);
    [[nodiscard]] TermId visit(syntax::TypeExpr const& type, syntax::FunctionType const& node);
    [[nodiscard]] TermId visit(syntax::TypeExpr const& type, syntax::ConditionedType const& node);
    [[nodiscard]] TermId visit(syntax::TypeExpr const& type, syntax::ErrorType const& node);

    template <NotSupported Node>
    [[nodiscard]] TermId visit(syntax::TypeExpr const& type, Node const& /*node*/)
    {
        notSupported(type.range, NotSupportedName<Node>);
        return _unifier.any();
    }

    // }}}
    // {{{ Statements

    void visitAll(std::span<syntax::StmtPtr const> statements);
    void statement(syntax::Stmt const& statement);
    void checkLoopBody(syntax::Clauses const& clauses, syntax::Expr const& body);
    /// Checks an expression whose value is not used.
    void checkUnused(syntax::Expr const& expr);
    void visit(syntax::Stmt const& statement, syntax::ExprStmt const& node);
    void visit(syntax::Stmt const& statement, syntax::Let const& let);
    void visit(syntax::Stmt const& statement, syntax::ModuleDecl const& module);
    void visit(syntax::Stmt const& statement, syntax::While const& loop);
    void visit(syntax::Stmt const& statement, syntax::For const& loop);
    void visit(syntax::Stmt const& statement, syntax::Assert const& node);
    void visit(syntax::Stmt const& statement, syntax::Assume const& node);

    // These have no types.
    void visit(syntax::Stmt const& /*statement*/, syntax::ImportStmt const& /*node*/) {}

    void visit(syntax::Stmt const& /*statement*/, syntax::OpenStmt const& /*node*/) {}

    void visit(syntax::Stmt const& /*statement*/, syntax::Break const& /*node*/) {}

    void visit(syntax::Stmt const& /*statement*/, syntax::Continue const& /*node*/) {}

    void visit(syntax::Stmt const& /*statement*/, syntax::ErrorStmt const& /*node*/) {}

    template <NotSupported Node>
    void visit(syntax::Stmt const& statement, Node const& /*node*/)
    {
        notSupported(statement.range, NotSupportedName<Node>);
    }

    // }}}
    // {{{ Expressions

    /// Visits an expression.
    /// @param expected The type that it must have; a variable if nothing is known.
    void check(syntax::Expr const& expr, TermId expected);
    /// Visits an expression of which nothing is expected.
    /// @return Its type.
    [[nodiscard]] TermId infer(syntax::Expr const& expr);

    void visit(syntax::Expr const& expr, syntax::NumberLit const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::StringLit const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::BoolLit const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::UnitLit const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Name const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Placeholder const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::PlaceholderLambda const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Paren const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Tuple const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::List const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Range const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Interpolation const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Unary const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Binary const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Call const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Index const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Field const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Lambda const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::If const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::LetIn const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Block const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Unreachable const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::ErrorExpr const& node, TermId expected);

    template <NotSupported Node>
    void visit(syntax::Expr const& expr, Node const& /*node*/, TermId expected)
    {
        notSupported(expr.range, NotSupportedName<Node>);
        giveUp(expr, expected);
    }

    /// The parameter and result of a function type.
    struct Step
    {
        TermId parameter; ///< The type of the next argument.
        TermId result;    ///< The type after that.
    };

    /// Takes a parameter off a type. A type that is not known becomes that of a function.
    /// @return Its parts, or nothing if it is no function.
    [[nodiscard]] std::optional<Step> stepOf(TermId type);
    [[nodiscard]] std::optional<uint32_t> fixedArgumentsOf(syntax::Expr const& callee) const;
    void tooManyArguments(syntax::Call const& call, std::size_t taken, TermId type);

    // }}}
    // {{{ Operators

    void arithmetic(syntax::Expr const& expr, syntax::Binary const& node, TermId expected);
    void comparison(syntax::Expr const& expr, syntax::Binary const& node, TermId expected);
    void logic(syntax::Expr const& expr, syntax::Binary const& node, TermId expected);
    void assign(syntax::Expr const& expr, syntax::Binary const& node, TermId expected);
    void pipe(syntax::Expr const& expr, syntax::Binary const& node, TermId expected);
    void compose(syntax::Expr const& expr, syntax::Binary const& node, TermId expected);
    void cons(syntax::Expr const& expr, syntax::Binary const& node, TermId expected);
    void append(syntax::Expr const& expr, syntax::Binary const& node, TermId expected);
    void defaultValue(syntax::Expr const& expr, syntax::Binary const& node, TermId expected);
    /// @return Whether an operand is a number; otherwise it has been reported.
    [[nodiscard]] bool requireNumber(syntax::Expr const& operand, TermId type, std::string_view sign);
    /// Reports a wrong operand if one of the two is a text.
    void wrongTextOperator(syntax::Expr const& expr, syntax::Binary const& node, std::string_view sign);

    struct OperatorInfo;
    static std::span<OperatorInfo const> operators();

    // }}}

    ResolvedFile const& _file;
    Unifier& _unifier;
    TypeErrors& _errors;
    BuiltinSchemes _builtins;
    InferredTypes _result;
    uint32_t _level = 0;                              ///< How deep the current definition or statement is.
    Locals _locals;                                   ///< Those of the current function or `main`.
    std::vector<std::optional<Definition>> _topLevel; ///< By BindingId.
    std::vector<OpenUse> _openUses;
    /// The type variables that the definitions around the current place name, the innermost last.
    std::vector<std::map<std::string, TermId, std::less<>>> _typeVariables { 1 };
    std::vector<std::pair<std::string, TermId>> _conditionNames; ///< What ConditionRef refers to.
    std::vector<TermId> _placeholders; ///< The parameters of the PlaceholderLambdas around the current place.
    /// The functions behind a `|>`, with what is passed to them.
    std::unordered_map<syntax::NodeId, syntax::Expr const*> _pipedInto;
    std::vector<std::pair<syntax::Expr const*, TermId>> _numbers; ///< The literals, to see whether they fit.
};

} // namespace endo::frontend
