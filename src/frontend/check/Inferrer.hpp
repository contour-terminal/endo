// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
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
#include <frontend/check/CommandPlaces.hpp>
#include <frontend/check/DeclaredTypes.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/Resolver.hpp>
#include <frontend/check/TypeAliases.hpp>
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
    /// The expressions and patterns whose type has a condition and no arguments, with its name. In `typeOf`,
    /// they have the type that it is made of.
    std::unordered_map<syntax::NodeId, TypeName> conditions;
    /// What the variables stand for at each use of something generic.
    std::unordered_map<syntax::NodeId, std::vector<TermId>> typeArguments;
    /// The type of each name that a definition gives, by the node of its NamePattern. For a property it is
    /// the type of its value, by the nodes of `get` and `set`.
    std::unordered_map<syntax::NodeId, InferredScheme> definitions;
    /// The fields that are a function of a built-in type or of the file, by their nodes.
    std::unordered_map<syntax::NodeId, MemberUse> members;
    /// Where each command stands.
    std::unordered_map<syntax::NodeId, CommandPlace> commands;
    /// The type variables of type declarations, and those whose definition has an error. It is no further
    /// error that they are not known.
    std::unordered_set<TermId> reported;
};

/// Finds out the types in a file, one definition after the other.
///
/// Every expression is visited once, with the type that is expected of it. That type can be unknown; then the
/// visit makes it known. The parts of a file are in several source files: InferrerDefinition.cpp has
/// definitions and types as written, InferrerProperty.cpp properties, InferrerPattern.cpp patterns,
/// InferrerStatement.cpp statements, InferrerExpr.cpp expressions, InferrerBranch.cpp what has several
/// branches, InferrerOperator.cpp operators, InferrerTypeDecl.cpp type declarations, InferrerRecord.cpp
/// records and fields, InferrerUnion.cpp unions and types with a condition, InferrerExit.cpp what can fail,
/// InferrerImport.cpp what other files define,
/// InferrerSequence.cpp what runs later or gives several values, and InferrerCommand.cpp commands.
class Inferrer
{
  public:
    /// @param file The file.
    /// @param catalogue The built-in names.
    /// @param imported The modules that the file imports; must outlive this object.
    /// @param declared Receives the types with a name.
    /// @param unifier Receives the types.
    /// @param errors Receives the errors.
    Inferrer(ResolvedFile const& file,
             Catalogue const& catalogue,
             ModuleExports const& imported,
             DeclaredTypes& declared,
             Unifier& unifier,
             TypeErrors& errors);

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
    /// Does something for a part of a clause. Whole numbers in it have no limits.
    void inCondition(std::function<void()> const& work);
    /// Checks the condition of a clause.
    void checkCondition(syntax::Expr const& condition);
    /// Checks the clauses of a function or loop.
    /// @param result The type of `result` in an `ensures`; nothing for a loop.
    void checkClauses(syntax::Clauses const& clauses, std::optional<TermId> result);
    /// @return The type of a computation with whole numbers of a type: in a condition, one without limits.
    [[nodiscard]] TermId computedType(TermId type);
    [[nodiscard]] Target const* targetOf(syntax::NodeId node) const;
    /// Gives an expression the type of what its name refers to.
    void use(syntax::Expr const& expr, TermId expected);
    /// @return The type of what a target refers to; null after an error, which has been reported.
    [[nodiscard]] InferredScheme const* schemeOf(Target const& target);
    [[nodiscard]] InferredScheme const* schemeOfType(TypeRef const& type);

    // }}}
    // {{{ Helpers

    [[nodiscard]] TermId fresh() { return _unifier.variable(_level); }

    [[nodiscard]] TermId freshNumber(NumberMask numbers) { return _unifier.variable(_level, numbers); }

    [[nodiscard]] TermId primitive(typedtree::Primitive type) const { return _unifier.primitive(type); }

    /// Tries to make use of what is expected. That it does not fit is reported later, by give().
    void expect(TermId expected, TermId actual) { std::ignore = _unifier.unify(expected, actual); }

    /// Makes the type of an expression the expected one, or reports that it is another one.
    void give(syntax::Expr const& expr, TermId expected, TermId actual);
    /// Reports that a value has the base type of the type with a condition that is expected.
    /// @return Whether that is what is wrong.
    [[nodiscard]] bool reportMissingConversion(syntax::Expr const& expr, TermId expected, TermId actual);
    /// Marks an expression as wrong, after an error.
    void giveUp(syntax::Expr const& expr, TermId expected);
    /// Adds a limit to the type of an expression, or reports that it does not meet it.
    void limit(syntax::Expr const& expr, TermId type, TypeLimit limit);

    /// Runs a function one level deeper. The numbers that are open after that take their default.
    void deeper(std::function<void()> const& body);

    // }}}
    // {{{ Definitions

    /// Whether a function can be written with another type of its result.
    enum class ResultChoice : uint8_t
    {
        Fixed, ///< What uses it decides, as for a lambda and `set`.
        Free,  ///< Its author decides.
    };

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
    /// @param choice Whether the program could give the function another result.
    void inferBody(syntax::Binding const& binding, Head& head, ResultChoice choice);
    /// @return Whether a name refers to a case of a union, or to a type that is used as a function.
    [[nodiscard]] bool isCase(syntax::Expr const& expr) const;
    /// @return Whether an expression is a function or literal, so that its type can be generic. A
    ///         call is none: it can make a `ref`, which has to have one type.
    [[nodiscard]] bool isFunctionOrLiteral(syntax::Expr const& expr) const;
    /// @return Whether the type of a definition can be generic.
    [[nodiscard]] bool isGeneric(syntax::Let const& let, syntax::Binding const& binding) const;
    /// Records the type arguments of the uses of a group in itself, now that its types are final.
    /// @param firstOpenUse How many open uses there were before the group.
    void closeUses(syntax::Let const& let, std::size_t firstOpenUse);
    /// Reports a definition that cannot stand in a `let rec`.
    void notRecursive(syntax::Pattern const& pattern);
    /// Defines the names of a definition, with their final types.
    void finish(syntax::Let const& let, syntax::Binding const& binding, Head const& head);
    void finishGeneric(syntax::Pattern const& pattern, Head const& head);
    void finishValue(syntax::Let const& let, syntax::Pattern const& pattern, TermId type);
    /// Reports type variables with a tick in the type of a value, which cannot be generic.
    /// @return The type that the value gets.
    [[nodiscard]] TermId withoutTickNames(SourceRange range, TermId type);
    /// Checks that the value of a `let export` can be an environment variable.
    void checkExported(syntax::Pattern const& pattern, TermId type);

    /// What must be a text or can become one, for the messages.
    struct Textual
    {
        std::string_view what; ///< How it is called.
        std::string_view hint; ///< What to write instead; empty if it depends on the type only.
    };

    /// Checks that a value is a text, a truth value or a number.
    void checkTextual(SourceRange range, TermId type, Textual const& textual);
    /// Checks that a `get` has no parameters, and that a `set` gives no value.
    void checkAccessor(syntax::Accessor const& accessor, Head const& head);
    [[nodiscard]] TermId parameterType(syntax::Parameter const& parameter);

    // }}}
    // {{{ Patterns

    /// Gives a pattern its type, and defines its names.
    void bind(syntax::Pattern const& pattern, TermId type, Mutability mutability = Mutability::Fixed);
    void visit(syntax::Pattern const& pattern, syntax::WildcardPattern const& node, TermId type, Mutability);
    void visit(syntax::Pattern const& pattern, syntax::NamePattern const& node, TermId type, Mutability);
    void visit(syntax::Pattern const& pattern, syntax::LiteralPattern const& node, TermId type, Mutability);
    void visit(syntax::Pattern const& pattern, syntax::TuplePattern const& node, TermId type, Mutability);
    void visit(syntax::Pattern const& pattern, syntax::RecordPattern const& node, TermId type, Mutability);
    void visit(syntax::Pattern const& pattern,
               syntax::ConstructorPattern const& node,
               TermId type,
               Mutability);
    void visit(syntax::Pattern const& pattern, syntax::ListPattern const& node, TermId type, Mutability);
    void visit(syntax::Pattern const& pattern, syntax::ConsPattern const& node, TermId type, Mutability);
    void visit(syntax::Pattern const& pattern, syntax::OrPattern const& node, TermId type, Mutability);
    void visit(syntax::Pattern const& pattern, syntax::AsPattern const& node, TermId type, Mutability);
    void visit(syntax::Pattern const& pattern, syntax::ErrorPattern const& node, TermId type, Mutability);

    /// Makes the type of a value the one that a pattern is for, or reports that it is another one.
    void fitPattern(syntax::Pattern const& pattern, TermId type, TermId needed);
    /// Checks how many values stand behind the name of a case.
    /// @return Whether they are as many as it holds; otherwise it has been reported.
    [[nodiscard]] bool checkCaseParts(syntax::Pattern const& pattern,
                                      syntax::ConstructorPattern const& node,
                                      std::size_t count);
    /// Gives each name the same type in all alternatives of a pattern.
    void joinAlternatives(syntax::OrPattern const& node, Mutability mutability);

    // }}}
    // {{{ Type declarations

    /// Finds out what the types with a name are made of, before anything else is looked at.
    void declareTypes();
    void declareBuiltinRecords();
    void declareBuiltinUnions();
    /// Declares the types of the modules that the file imports, and of those that they import.
    void declareImports();
    void declareImported(ModuleInterface const& module, TypeOrigin origin);
    /// @return A type of another file, or a function that fits everywhere if it has an error there.
    [[nodiscard]] InferredScheme importPart(std::optional<Scheme> const& type);
    /// Defines the functions and values of other files that the file uses.
    void defineImports();
    /// Checks the function behind each `closed by`, when the types of all functions are known.
    void checkClosings();
    void findClosedTypes();
    /// @return Whether a field of a record is declared with `mut`.
    [[nodiscard]] bool canChange(TypeName const& record, std::string const& field) const;
    /// @return Whether the left side of an assignment is such a field, of a name that can change.
    [[nodiscard]] bool isChangingField(syntax::Expr const& place);
    /// @return Whether a parameter can be assigned to, as one with `mut`.
    [[nodiscard]] static Mutability mutabilityOf(syntax::Parameter const& parameter) noexcept;
    /// @return Whether a type is `closed by` a function.
    [[nodiscard]] bool isClosed(TypeName const& type) const;
    void declareRecord(syntax::TypeDecl const& type, syntax::RecordDecl const& record, TypeName const& name);
    /// Reads a part of a type.
    /// @param self The type.
    /// @return The type of a function that takes a value of the type and returns the part.
    [[nodiscard]] TermId partOf(TermId self, syntax::TypeExpr const& part);
    void declareUnion(syntax::TypeDecl const& type, syntax::UnionDecl const& cases, TypeName const& name);
    [[nodiscard]] DeclaredAlias aliasFrom(syntax::TypeDecl const& type,
                                          syntax::AliasDecl const& alias,
                                          TypeName const& name);
    /// Reports the types with a condition that are made of themselves, and declares all others.
    void addAliases(std::vector<std::pair<syntax::TypeDecl const*, DeclaredAlias>> aliases);
    /// Makes the type variables of a declaration known until the end of the current _tickNames.
    std::vector<TermId> enterTypeParameters(syntax::TypeDecl const& type);
    void reportUndeclared(syntax::TypeDecl const& type);

    // }}}
    // {{{ Records and fields

    /// How the fields in braces are used.
    enum class FieldUse : uint8_t
    {
        Literal, ///< All fields of a new record.
        Copy,    ///< Those that a copy changes.
        Pattern, ///< Those that a pattern looks at.
    };

    /// Finds the record type of some braces. What is wrong with it is reported.
    /// @param range The braces.
    /// @param fields The names in them.
    /// @param known What is known about the type; a variable becomes the type that is found.
    /// @param match Whether they must be all fields.
    /// @return The type, or null after an error.
    [[nodiscard]] DeclaredRecord const* recordFor(SourceRange range,
                                                  std::span<std::string_view const> fields,
                                                  TermId known,
                                                  FieldMatch match,
                                                  FieldUse use);
    [[nodiscard]] DeclaredRecord const* recordWith(SourceRange range,
                                                   std::span<std::string_view const> fields,
                                                   FieldMatch match,
                                                   FieldUse use);
    /// Reports that several records have some fields.
    void severalRecords(SourceRange range,
                        std::span<DeclaredRecord const* const> records,
                        std::string_view which);
    /// Reports fields that are missing or repeated.
    /// @return Whether there are none.
    [[nodiscard]] bool checkFieldNames(SourceRange range,
                                       DeclaredRecord const& record,
                                       std::span<std::string_view const> fields,
                                       FieldMatch match,
                                       FieldUse use);
    /// @return Whether a program can put values of a record type together; otherwise it has been reported.
    [[nodiscard]] bool canBeBuilt(SourceRange range, DeclaredRecord const& record);
    void checkFields(std::span<syntax::FieldInit const> fields, DeclaredRecord const& record, TermId type);
    /// @return The type of a field in a value of a record type.
    [[nodiscard]] TermId fieldOf(DeclaredField const& field, TermId record);
    void noField(SourceRange range, TermId type, std::string_view name);

    /// Finds the type of a field, of whatever kind it is.
    /// @return It, or nothing after an error, which has been reported.
    [[nodiscard]] std::optional<TermId> memberOf(syntax::Expr const& expr,
                                                 syntax::Field const& node,
                                                 TermId base);
    [[nodiscard]] std::optional<TermId> tuplePart(syntax::Expr const& expr,
                                                  syntax::Field const& node,
                                                  TermId base);
    /// Finds a function that can be written like a field of its argument.
    /// @return The type of the call with this one argument, or nothing if there is none.
    [[nodiscard]] std::optional<TermId> functionMember(syntax::Expr const& expr,
                                                       std::string_view name,
                                                       TermId base);
    [[nodiscard]] std::optional<TermId> useMember(syntax::Expr const& expr,
                                                  InferredScheme const& scheme,
                                                  MemberUse member,
                                                  TermId base);

    // }}}
    // {{{ Unions

    /// @return The type of a case as a function or value; null if its declaration has an error.
    [[nodiscard]] InferredScheme const* caseScheme(CaseRef const& ref);
    /// Finds the type of a field that every case of a union has.
    /// @return It, or nothing after an error, which has been reported.
    [[nodiscard]] std::optional<TermId> unionField(syntax::Expr const& expr,
                                                   DeclaredUnion const& type,
                                                   std::string_view name,
                                                   TermId base);

    // }}}
    // {{{ Types as written

    /// What a type is read for.
    enum class TypeUse : uint8_t
    {
        Check,   ///< Its errors are reported.
        Declare, ///< It is a part of a declaration that is looked at again later.
    };

    [[nodiscard]] TermId typeFrom(syntax::TypeExpr const& type);
    /// @return Whether a `ref` can hold values of a type; otherwise it has been reported.
    [[nodiscard]] bool checkContent(SourceRange range, TermId content);
    [[nodiscard]] TermId typeOr(syntax::TypePtr const& type, TermId otherwise);
    [[nodiscard]] TermId visit(syntax::TypeExpr const& type, syntax::NamedType const& node);
    [[nodiscard]] TermId visit(syntax::TypeExpr const& type, syntax::TickType const& node);
    [[nodiscard]] TermId visit(syntax::TypeExpr const& type, syntax::UnitType const& node);
    [[nodiscard]] TermId visit(syntax::TypeExpr const& type, syntax::TupleType const& node);
    [[nodiscard]] TermId visit(syntax::TypeExpr const& type, syntax::FunctionType const& node);
    [[nodiscard]] TermId visit(syntax::TypeExpr const& type, syntax::ConditionedType const& node);
    [[nodiscard]] TermId visit(syntax::TypeExpr const& type, syntax::ValueArgument const& node);
    [[nodiscard]] TermId visit(syntax::TypeExpr const& type, syntax::ErrorType const& node);

    /// Checks a value that is an argument of a type.
    /// @param argument The value.
    /// @param type The type that it must have.
    void checkValueArgument(syntax::TypeExpr const& argument, TermId type);

    // }}}
    // {{{ Statements

    void visitAll(std::span<syntax::StmtPtr const> statements);
    void statement(syntax::Stmt const& statement);
    /// Checks an expression whose value is not used.
    void checkUnused(syntax::Expr const& expr);
    void visit(syntax::Stmt const& statement, syntax::ExprStmt const& node);
    void visit(syntax::Stmt const& statement, syntax::Let const& let);
    void visit(syntax::Stmt const& statement, syntax::PropertyDecl const& property);
    void visit(syntax::Stmt const& statement, syntax::TypeDecl const& type);
    void visit(syntax::Stmt const& statement, syntax::ModuleDecl const& module);
    void visit(syntax::Stmt const& statement, syntax::While const& loop);
    void visit(syntax::Stmt const& statement, syntax::For const& loop);
    void visit(syntax::Stmt const& statement, syntax::Yield const& node);

    // These have no types.
    void visit(syntax::Stmt const& /*statement*/, syntax::ImportStmt const& /*node*/) {}

    void visit(syntax::Stmt const& /*statement*/, syntax::OpenStmt const& /*node*/) {}

    void visit(syntax::Stmt const& /*statement*/, syntax::Break const& /*node*/) {}

    void visit(syntax::Stmt const& /*statement*/, syntax::Continue const& /*node*/) {}

    void visit(syntax::Stmt const& /*statement*/, syntax::ErrorStmt const& /*node*/) {}

    void visit(syntax::Stmt const& /*statement*/, syntax::Assert const& node)
    {
        deeper([&] { checkCondition(*node.condition); });
    }

    void visit(syntax::Stmt const& /*statement*/, syntax::Assume const& node)
    {
        deeper([&] { checkCondition(*node.condition); });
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
    void visit(syntax::Expr const& expr, syntax::BuiltinName const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::ValueParameter const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::ValueFulfils const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Placeholder const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::PlaceholderLambda const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Paren const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Tuple const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::List const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Range const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Comprehension const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Record const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Update const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Interpolation const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Unary const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Binary const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Call const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Index const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Field const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Lambda const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::If const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Match const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::TryWith const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::TryFinally const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Lazy const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Seq const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::LetIn const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Block const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::CommandExpr const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::WordList const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::Unreachable const& node, TermId expected);
    void visit(syntax::Expr const& expr, syntax::ErrorExpr const& node, TermId expected);

    /// Visits an operand.
    /// @return Its type; for one with a condition the type that it is made of.
    [[nodiscard]] TermId inferPlain(syntax::Expr const& expr) { return _aliases.plain(infer(expr)); }

    /// The type of several expressions that must have the same one.
    struct Joined
    {
        std::optional<TermId> type; ///< It; nothing if there is none, which has not been reported.
        TermId actual {};           ///< The type of the last one.
    };

    /// Visits one more expression that has the same type as others before it.
    /// @param type The type of those before it; a variable if it is the first one.
    [[nodiscard]] Joined inferNext(syntax::Expr const& expr, TermId type);
    /// @param kind A type with one part, such as a list.
    /// @return The type of its part, if that is known from what is expected; else a new variable.
    [[nodiscard]] TermId elementOf(TermId expected, TermKind kind);
    /// Visits the list or sequence that a loop or comprehension goes over.
    /// @return The type of its elements.
    [[nodiscard]] TermId checkSource(syntax::Expr const& source);

    /// The type that several branches have in common.
    struct Branches
    {
        TermId type {}; ///< It, as far as it is known.
        bool isExpected =
            false; ///< Whether it is given from outside, so that each branch is wrong on its own.
        /// What to write if only some branches give a result, and others nothing.
        std::string_view hintForResult =
            "write Ok () in the one that gives no result, on a line behind the rest";
        /// What to write if only some branches give any other value; empty if there is no suggestion.
        std::string_view hintForValue;
    };

    [[nodiscard]] Branches branchesOf(TermId expected);
    /// @param expr An `if` or `match`.
    [[nodiscard]] Branches branchesOf(syntax::Expr const& expr, TermId expected);
    void checkBranch(syntax::Expr const& body, Branches& branches);
    /// Adds the type of a branch.
    void addBranch(SourceRange range, TermId type, Branches& branches);
    /// Gives the whole expression the type of its branches.
    void finishBranches(syntax::Expr const& expr, TermId expected, Branches const& branches);
    /// Checks the arms of a `match` or `try`.
    /// @param subject The type of what is matched.
    void checkArms(std::span<syntax::Arm const> arms, TermId subject, Branches& branches);

    /// Visits the arguments of a call.
    void checkArguments(std::span<syntax::ExprPtr const> arguments, std::span<TermId const> parameters);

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
    void tooManyArguments(syntax::Call const& call, std::size_t taken, TermId type, std::string hint);
    /// @param call A call with more arguments than the one that its function takes.
    /// @param parameter The type of the parameter.
    /// @param argument The type of the first argument.
    /// @return How to pass the result of a call instead, as in `not (isEmpty xs)`; empty if the first
    /// argument
    ///         is no function, or belongs there.
    [[nodiscard]] std::string nestedCallHint(syntax::Call const& call, TermId parameter, TermId argument);

    // }}}
    // {{{ What can fail

    /// What a `?` leaves.
    enum class ExitKind : uint8_t
    {
        Nothing,  ///< It is an error to use it here, and so are commands.
        Cleanup,  ///< It is an error to use it here, in a `finally` part.
        Function, ///< A function or lambda.
        Try,      ///< The body of a `try … with`.
        File,     ///< The whole script or session file, which then ends.
    };

    /// What is known about the `?` and failing commands that leave a function.
    enum class ExitUse : uint8_t
    {
        Unused,   ///< There is none so far.
        Used,     ///< There is one, so the function must give an option or a result.
        Reported, ///< That the function gives something else has been reported.
    };

    /// Where a `?` leads to.
    struct Exit
    {
        ExitKind kind {};       ///< What it leaves.
        TermId type {};         ///< What it must give: the result of the function, or what the `try` handles.
        std::string_view name;  ///< For Nothing and Cleanup: what is around it, for the message.
        ResultChoice choice {}; ///< For Function.
        ExitUse use {};         ///< For Function.
    };

    /// Runs a function in which a `?` leads to another place.
    void within(Exit exit, std::function<void()> const& body);
    void propagate(syntax::Expr const& expr, syntax::Unary const& node, TermId expected);
    /// Finds the option or result whose value an operator takes out.
    /// @param sign The operator.
    /// @param hint What to do if it is another type.
    /// @return Its type, or nothing after an error, which has been reported.
    [[nodiscard]] std::optional<TermId> wrappedType(syntax::Expr const& operand,
                                                    TermId type,
                                                    std::string_view sign,
                                                    std::string hint = {});
    /// @return What to write instead of `x |> f ?| 0`, where the `?|` belongs to `f`; empty for all others.
    [[nodiscard]] std::string pipedDefaultHint(syntax::Expr const& expr,
                                               syntax::Binary const& node,
                                               TermId left);
    /// Reports that a function that a `?` or a failing command leaves ends with something else than an option
    /// or a result.
    /// @return Whether that is what is wrong. It is reported once for each function.
    [[nodiscard]] bool reportEnd(syntax::Expr const& expr, TermId expected, TermId actual);

    /// What passes a failure on, for the message if that is not possible.
    struct Leaving
    {
        std::string_view what;   ///< It.
        std::string_view hint;   ///< What to write instead.
        std::string_view result; ///< Another result for the function that helps; empty if there is none.
    };

    /// @return Whether the function around the current place could give a result instead. One that does so
    /// already gives another one for a reason.
    [[nodiscard]] bool canGiveResult() const;
    /// Makes the place where a `?` leads to take what it passes on.
    /// @param wrapped The type of its operand.
    /// @return Whether that is possible; otherwise it has been reported.
    [[nodiscard]] bool leaveWith(syntax::Expr const& expr,
                                 TermId wrapped,
                                 Exit const& exit,
                                 Leaving const& leaving);
    /// Adds the type of a value that is taken out of an expression to those of some branches.
    void addValue(syntax::Expr const& expr, TermId value, Branches& branches);
    /// Finds the value of the body of a `try`, and what its arms handle.
    /// @param handled What a `?` in the body gives; a variable if there is none.
    /// @param errorsBefore The number of errors in front of the body.
    [[nodiscard]] TermId valueOfTry(syntax::Expr const& body,
                                    TermId type,
                                    TermId handled,
                                    std::size_t errorsBefore);
    void optionalField(syntax::Expr const& expr, syntax::Field const& node, TermId expected);
    /// Checks that what `let use` or `let manual` defines is a value that must be closed.
    void checkClosable(syntax::Let const& let, syntax::Pattern const& pattern, TermId type);

    // }}}
    // {{{ Commands

    /// What becomes of the value of a function in a pipeline.
    enum class StageUse : uint8_t
    {
        Input,   ///< The next command reads it.
        Printed, ///< It is printed.
        Shown, ///< A text is printed, and any other value shown: at the end of a command alone at the prompt.
        Value, ///< It is the value of the whole.
    };

    /// @return Whether an expression is all of a typed part, and not in a file.
    [[nodiscard]] bool isTypedAlone(syntax::Expr const& expr) const;

    /// Checks a name or target, or an argument that is a word.
    void checkWord(syntax::CommandArgument const& word);
    void checkCommandArgument(syntax::CommandArgument const& argument);
    /// Checks a list whose elements are arguments.
    void checkSplat(syntax::Expr const& list);
    void checkRedirect(syntax::Redirect const& redirect);
    void checkProgram(syntax::ProgramStage const& stage);
    void checkChangeDirectory(syntax::ProgramStage const& stage);
    [[nodiscard]] bool isTypedLine() const noexcept;
    [[nodiscard]] bool isRefused(BuiltinCommand const& builtin) const noexcept;
    void checkPromptCommand(syntax::ProgramStage const& stage, BuiltinCommand const& builtin);
    /// @return The type of the value that the function gives.
    [[nodiscard]] TermId checkFunctionStage(syntax::FunctionStage const& stage, StageUse use);
    /// Checks which commands can stand together.
    void checkPipeline(syntax::CommandExpr const& node);
    /// Makes the result of a command that of the function that it ends.
    /// @param printed Its type.
    /// @param captured The type that it would have in parentheses.
    void giveResult(syntax::Expr const& expr, TermId expected, TermId printed, TermId captured);
    /// Makes the function, `try` or file around a command take its error.
    /// @param printed The type of its result.
    void leaveOnFailure(syntax::Expr const& expr, TermId expected, TermId printed);

    // }}}
    // {{{ Operators

    void arithmetic(syntax::Expr const& expr, syntax::Binary const& node, TermId expected);
    void comparison(syntax::Expr const& expr, syntax::Binary const& node, TermId expected);
    void logic(syntax::Expr const& expr, syntax::Binary const& node, TermId expected);
    void assign(syntax::Expr const& expr, syntax::Binary const& node, TermId expected);
    void assignProperty(syntax::Binary const& node, ShellProperty const& property);
    void pipe(syntax::Expr const& expr, syntax::Binary const& node, TermId expected);
    void compose(syntax::Expr const& expr, syntax::Binary const& node, TermId expected);
    void cons(syntax::Expr const& expr, syntax::Binary const& node, TermId expected);
    void append(syntax::Expr const& expr, syntax::Binary const& node, TermId expected);
    void defaultValue(syntax::Expr const& expr, syntax::Binary const& node, TermId expected);
    /// Checks the right operand of an operator whose operands are lists, or the end of one.
    /// @param list The type of the left one, or of a list of it.
    void checkRest(syntax::Expr const& expr, syntax::Binary const& node, TermId list, TermId expected);
    /// @return Whether a type is a number type without a fraction, or a variable that can only become one.
    [[nodiscard]] bool isWholeNumber(TermId type) const;
    /// @return Whether the sides of an operator in a condition keep their own types. These are whole numbers,
    /// and a
    ///         condition says nothing about the types in the program. Only a number that is written there
    ///         gets the type of the other side.
    [[nodiscard]] bool standAlone(syntax::Binary const& node, TermId left, TermId right) const;
    /// Lets the type of a wrong operand cause no further errors.
    void giveUpOperand(syntax::Expr const& operand, TermId type);
    /// @return Whether an operand is a number; otherwise it has been reported.
    [[nodiscard]] bool requireNumber(syntax::Expr const& operand, TermId type, std::string_view sign);
    /// Checks an operator if one of its operands is a size or a time.
    /// @param sign How the operator is written.
    /// @param left The type of the left operand.
    /// @param right The type of the right operand.
    /// @return Whether it is; what is wrong has been reported then.
    [[nodiscard]] bool quantityArithmetic(syntax::Expr const& expr,
                                          syntax::Binary const& node,
                                          std::string_view sign,
                                          TermId left,
                                          TermId right,
                                          TermId expected);
    /// Reports a wrong operand if one of the two is a text.
    void wrongTextOperator(syntax::Expr const& expr, syntax::Binary const& node, std::string_view sign);

    struct OperatorInfo;
    static std::span<OperatorInfo const> operators();

    // }}}

    ResolvedFile const& _file;
    std::set<std::pair<std::string, std::string>>
        _changingFields;                             ///< The types of the file, with their `mut` fields.
    std::set<std::string, std::less<>> _closedTypes; ///< The types of the file with `closed by`.
    Catalogue const& _catalogue;
    ModuleExports const& _imported;
    DeclaredTypes& _declared;
    Unifier& _unifier;
    TypeErrors& _errors;
    BuiltinSchemes _builtins;
    TypeAliases _aliases;
    InferredTypes _result;
    TypeUse _typeUse = TypeUse::Check;                ///< What types are read for.
    uint32_t _level = 0;                              ///< How deep the current definition or statement is.
    Locals _locals;                                   ///< Those of the current function or `main`.
    std::vector<std::optional<Definition>> _topLevel; ///< By BindingId.
    std::map<ImportRef, Definition> _importedValues;  ///< What the file uses of other files.
    std::vector<OpenUse> _openUses;
    /// The functions at the top level that are defined so far, the last one of each name.
    std::map<std::string, typedtree::BindingId, std::less<>> _functionsByName;
    std::string _modulePath; ///< The inline modules around the current place, each with a dot behind it.

    /// The names with a tick that a definition uses.
    struct TickNames
    {
        uint32_t level {};                                 ///< The level of the definition.
        std::map<std::string, TermId, std::less<>> types;  ///< The type variables.
        std::map<std::string, TermId, std::less<>> values; ///< The value parameters, each with its type.
    };

    /// Those of the definitions around the current place, the innermost last.
    std::vector<TickNames> _tickNames;
    std::vector<Exit> _exits;         ///< Where a `?` leads to, the innermost place last.
    std::vector<Branches> _sequences; ///< The type of the elements of each `seq`, as they were found.
    /// The `yield`s that stand where they can, with the index of their `seq`.
    std::unordered_map<syntax::Yield const*, std::size_t> _yields;
    /// Each `if` and `match` in a sequence whose branches can add to it.
    std::unordered_set<syntax::NodeId> _branchesWithYield;
    std::unordered_set<syntax::Yield const*> _yieldsInTry; ///< Those that only a `try` keeps from adding.
    uint32_t _conditions =
        0;                 ///< How many conditions and value arguments of types are around the current place.
    uint32_t _clauses = 0; ///< How many of these are conditions of clauses.
    std::optional<Definition> _clauseResult; ///< What `result` or `self` is in the clause at hand.
    std::vector<TermId> _placeholders; ///< The parameters of the PlaceholderLambdas around the current place.
    /// The functions behind a `|>`, with what is passed to them.
    std::unordered_map<syntax::NodeId, syntax::Expr const*> _pipedInto;
    std::vector<TermId> _emptyRests; ///< The types of the elements of each empty `...rest`.
    std::vector<std::pair<syntax::Expr const*, TermId>> _numbers; ///< The literals, to see whether they fit.
};

} // namespace endo::frontend
