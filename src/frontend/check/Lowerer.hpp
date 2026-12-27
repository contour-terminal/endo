// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/ClauseFinder.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/LoweringNames.hpp>
#include <frontend/check/NotLowered.hpp>
#include <frontend/check/Ownership.hpp>
#include <frontend/check/SessionPart.hpp>
#include <frontend/check/TreeDeclarations.hpp>
#include <frontend/check/TreeUses.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <typedtree/Tree.hpp>

/// The work behind lower(): it walks over the syntax tree and builds the typed tree from below.
///
/// Only what is nested in the source leads to nested calls; statements are visited one after the other.
namespace endo::frontend
{

using typedtree::ExprId;
using typedtree::LocalId;
using typedtree::PatternId;
using Position = typedtree::CallPosition;
using typedtree::TypeId;

enum class Promises : std::uint8_t; // See Lowering.hpp.

/// Lowers one file. See Lowering.hpp.
class Lowerer
{
  public:
    /// @param file The file; must outlive this object.
    /// @param ownership See lower(); must outlive this object.
    /// @param catalogue The built-in functions; must outlive this object.
    /// @param imported The modules that the file imports; must outlive this object.
    /// @param diagnostics Receives what is not supported yet; must outlive this object.
    /// @param part See lower(); must outlive this object.
    /// @param moduleName See lower().
    /// @param promises See lower().
    Lowerer(TypedFile const& file,
            Ownership const& ownership,
            Catalogue const& catalogue,
            ModuleExports const& imported,
            Diagnostics& diagnostics,
            SessionPart const* part,
            std::string moduleName,
            Promises promises);

    /// @return The tree; nothing if the file uses something that is not supported yet.
    [[nodiscard]] std::optional<typedtree::Tree> run() &&;

  private:
    // {{{ What is known about names

    /// A function or value at the top level.
    struct TopLevelInfo
    {
        uint32_t arity = 0;     ///< The number of parameters; 0 for a value.
        bool isMutable = false; ///< Whether it can be assigned.
        /// The environment variable that has its value as text; empty if there is none.
        std::string exportedAs;
        /// For a variable, the clauses of its definition, among which are the conditions of its type.
        syntax::Clauses const* clauses = nullptr;
        /// For a function with a `...rest`: how many parameters stand in front of it.
        std::optional<uint32_t> fixedArguments;
    };

    /// A local of the tree.
    struct LocalInfo
    {
        TypeId type {};                         ///< Its type.
        std::size_t frame = 0;                  ///< The number of the frame that binds it.
        bool isMutable = false;                 ///< Whether it can be assigned.
        std::optional<uint32_t> fixedArguments; ///< See TopLevelInfo.
    };

    /// A function or lambda that is being lowered, or `main`.
    struct Frame
    {
        std::set<LocalId> captures; ///< The locals from outside that it uses.
        ClauseKinds notChecked;     ///< The clauses in it that are left out.
    };

    /// Copies of a function or value that is generic and stands inside a function. In the tree a local has
    /// one type, so there is a copy for each set of type arguments.
    struct GenericGroup
    {
        /// One set of type arguments.
        struct Copy
        {
            std::vector<TypeId> arguments; ///< What each variable of the group stands for.
            std::vector<LocalId> locals;   ///< The local of each definition.
        };

        std::span<syntax::Binding const> bindings; ///< One definition, or all of a `let rec`.
        SourceRange range;                         ///< The place of the definition.
        syntax::Recursion recursion {};            ///< Whether they can use themselves.
        std::vector<uint32_t> variables;           ///< The type variables of all of them.
        /// For each variable the place of the first one that is the same: each definition of a `let rec …
        /// and` has numbers of its own.
        std::vector<std::size_t> first;
        std::vector<Copy> copies;                           ///< Those that are needed so far.
        std::map<std::vector<TypeId>, std::size_t> numbers; ///< The number of each copy by its arguments.
        std::optional<std::size_t> current;                 ///< The copy that is being lowered.
        std::size_t frame = 0; ///< The number of the frame that its block belongs to.
        std::size_t place = 0; ///< The number of the statement whose place they take.
    };

    /// A name of the source whose definition is generic.
    struct GenericName
    {
        GenericGroup* group {};             ///< Its group.
        std::size_t index = 0;              ///< Its number in the group.
        std::vector<std::size_t> positions; ///< Where its own variables are in those of the group.
    };

    /// What the type variables stand for in a copy of a generic definition.
    struct Replacement
    {
        std::map<uint32_t, TypeId> variables;     ///< The type for each variable.
        std::unordered_map<TypeId, TypeId> types; ///< The types that were asked for so far.
    };

    /// Where `?` leads to.
    struct Exit
    {
        std::optional<typedtree::TryId> target; ///< The `try`; nothing for the function.
        TypeId type {};                         ///< The option or result that leaves with it.
        /// The clauses of the function, if it has an `ensures`: that is also about what leaves early.
        syntax::Clauses const* promises = nullptr;
    };

    /// What is known inside one function at the top level, or in `main`.
    /// A function that belongs to a type, see liftConditions().
    struct ConditionFunction
    {
        typedtree::Target target; ///< The function.
        uint32_t arity = 0;       ///< The number of its parameters: 1, and one for each value of the type.
    };

    /// How a value parameter of a type is computed.
    struct ValueSource
    {
        LocalId local {};                          ///< The value itself, or one of a type that has it.
        std::optional<typedtree::Target> equation; ///< Computes it of `local`; nothing if that is the value.
        syntax::NodeId type {};                    ///< With an equation: the type of the parameter.
    };

    struct Body
    {
        std::vector<LocalInfo> locals;                     ///< The locals of the tree, by their number.
        std::unordered_map<LocalId, LocalId> names;        ///< For locals of the source, that of the tree.
        std::unordered_map<LocalId, GenericName> generics; ///< The locals of the source that are generic.
        /// TopLevelInfo::clauses for the locals of the source that are variables.
        std::unordered_map<LocalId, syntax::Clauses const*> variables;
        /// For a parameter with `mut` whose value has to be closed, by its variable: the `ref` of the caller.
        /// It always has the current value, so that the caller can close that if this function fails.
        std::unordered_map<LocalId, LocalId> cells;
        /// Where the value parameters come from that types name here, as the `'n` of `Vec<'a, 'n>`.
        std::map<std::string, ValueSource, std::less<>> values;
        /// The parameters that are functions and have a condition for what they get, see
        /// typedtree::conditionOfParameter().
        std::map<LocalId, ConditionFunction> functionNeeds;
        std::vector<Frame> frames; ///< The function and the lambdas around this place.
        std::vector<Exit> exits;   ///< The functions and `try`s around this place; none in `main`.
        uint32_t tryCount = 0;     ///< The number of `try`s so far.
        Replacement replacement;   ///< That of the current copy.
    };

    // }}}
    // {{{ Lowerer.cpp: the tree, types and locals

    /// Adds an expression with the marks that it needs.
    ExprId add(typedtree::ExprKind kind, TypeId type, SourceRange range, std::vector<ExprId> children = {});
    [[nodiscard]] ExprId unitAt(SourceRange range);
    [[nodiscard]] TypeId primitive(typedtree::Primitive type);
    /// @return The type of an expression or pattern, in the current copy.
    [[nodiscard]] TypeId typeOf(syntax::NodeId node, SourceRange range);

    [[nodiscard]] TypeId typeOf(syntax::Expr const& expr) { return typeOf(expr.id, expr.range); }

    [[nodiscard]] TypeId typeOf(syntax::Pattern const& pattern) { return typeOf(pattern.id, pattern.range); }

    [[nodiscard]] std::vector<TypeId> typeArgumentsOf(syntax::NodeId node);
    /// @return A type with the type variables of the current copy replaced.
    [[nodiscard]] TypeId replaced(TypeId type);
    /// @return The type behind a number of parameters.
    [[nodiscard]] TypeId resultOf(TypeId type, std::size_t parameters) const;

    template <typename Kind>
    [[nodiscard]] Kind const* typeAs(TypeId type) const
    {
        return std::get_if<Kind>(&_tree.types()[type]);
    }

    [[nodiscard]] bool isText(TypeId type) const;
    [[nodiscard]] Target const* targetOf(syntax::NodeId node) const;
    /// @return The name of the top level that a node defines or uses; null if it is anything else, such as a
    ///         case.
    [[nodiscard]] TopLevelRef const* topLevelOf(syntax::NodeId node) const;

    /// Makes a new local in the current frame.
    [[nodiscard]] LocalId newLocal(TypeId type, bool isMutable = false);
    /// Makes the local for a name of the source.
    [[nodiscard]] LocalId bindName(syntax::Pattern const& name, bool isMutable = false);
    /// Remembers that the current function uses a local.
    void noteUse(LocalId local);
    [[nodiscard]] ExprId localAt(LocalId local, SourceRange range);

    void notSupported(SourceRange range, std::string_view what);
    /// Reports a mistake in endo itself, once. There will be no tree.
    void internalError(SourceRange range, std::string_view what);
    /// Reports something and @return an expression that stands for it. There will be no tree.
    [[nodiscard]] ExprId lost(SourceRange range, std::string_view what);

    /// Notes that the current function has clauses without checks.
    void leaveOut(ClauseKinds const& kinds);
    /// Notes that a value of a type is made whose condition is not checked, if it has one.
    /// @param caseName The case; empty for a record.
    void leaveOutConditionOf(TypeId type, std::string const& caseName = {});
    /// @return The conditions in the declaration of a type; null if nothing is known about it.
    [[nodiscard]] TypeConditions const* findConditions(typedtree::NamedType const& type) const;
    [[nodiscard]] static std::vector<typedtree::ClauseKind> notCheckedIn(Frame const& frame);

    // }}}
    // {{{ LowererTop.cpp: the top level

    /// Collects what the statements define, and declares their types.
    /// @param module The names of the inline modules around them, each with a `.` behind it.
    void collectTopLevel(std::span<syntax::StmtPtr const> statements, std::string const& module = {});
    void collect(syntax::Let const& let);
    void declareType(syntax::Stmt const& statement, syntax::TypeDecl const& type, std::string const& module);
    void useModule(syntax::ImportStmt const& node);
    void lowerTop(std::span<syntax::StmtPtr const> statements);

    template <typename Node>
    void top(syntax::Stmt const& statement, Node const& node)
    {
        // Tells an expression from nothing.
        if (auto const lowered = std::optional<ExprId> { this->statement(statement, node) })
            _main.push_back(*lowered);
    }

    void top(syntax::Stmt const& statement, syntax::ExprStmt const& node);
    void top(syntax::Stmt const& statement, syntax::Let const& let);
    void top(syntax::Stmt const& statement, syntax::ModuleDecl const& module);
    void topFunction(syntax::Let const& let, syntax::Binding const& binding, TopLevelRef target);
    void topValue(syntax::Let const& let, syntax::Binding const& binding, SourceRange range);
    void closeAtEnd(syntax::Pattern const& target, std::optional<typedtree::BindingId> when);
    void addTopValue(syntax::Let const& let, syntax::Pattern const& name);

    /// @return Whether the bindings of the top level stay when the file has run, as those of a session file
    ///         do: later lines of the prompt use them, and functions that the file has given to the shell.
    [[nodiscard]] bool outlivesCommand() const noexcept
    {
        return _file.resolved.kind == typedtree::FileKind::Session;
    }

    /// Writes the value of a name at the top level into its environment variable.
    /// @param name The variable, see TopLevelInfo::exportedAs.
    /// @param value The value.
    /// @param range The place of the whole statement, which the name gets too.
    [[nodiscard]] ExprId setVariable(std::string name, ExprId value, SourceRange range, Position position);
    /// The same for a name for which TopLevelInfo::exportedAs is set.
    [[nodiscard]] ExprId setVariable(TopLevelRef target, TypeId type, SourceRange range, Position position);
    [[nodiscard]] std::vector<typedtree::Generic> genericsOf(syntax::NodeId name) const;

    // }}}
    // {{{ LowererPrompt.cpp: the value of a part of a typed line

    /// Lowers an expression as the only statement of a part: what it gives is shown or decides, by its type.
    void lowerBareValue(syntax::Expr const& expr);
    /// @return Leaves the part as a failure with code 1 and without a message.
    [[nodiscard]] ExprId failure(SourceRange range);
    [[nodiscard]] ExprId shown(ExprId value, SourceRange range);
    /// @param value A result.
    [[nodiscard]] ExprId shownOrFailed(ExprId value, SourceRange range);
    /// @param value A truth value.
    [[nodiscard]] ExprId decidingOrShown(ExprId value, SourceRange range);

    // }}}
    // {{{ LowererBlock.cpp: statements and definitions inside functions

    /// Lowers statements, and maybe an expression behind them.
    [[nodiscard]] ExprId block(std::span<syntax::StmtPtr const> statements,
                               syntax::Expr const* last,
                               SourceRange range,
                               TypeId type,
                               Position position,
                               std::vector<typedtree::LocalCleanup> cleanup = {});
    /// Lowers an expression and closes what is bound around it.
    [[nodiscard]] ExprId closing(syntax::Expr const& expr,
                                 std::vector<typedtree::LocalCleanup> cleanup,
                                 Position position);
    /// @return How an arm finishes its new values, in the order in which the tree binds them.
    [[nodiscard]] std::vector<typedtree::LocalCleanup> cleanupOf(syntax::Arm const& arm);
    /// Lowers the body of a loop, which finishes the elements of a new list.
    [[nodiscard]] ExprId roundOf(syntax::Stmt const& statement, syntax::For const& loop);
    /// @return The body of a `for` behind the checks of its `invariant`s.
    [[nodiscard]] ExprId checkedRound(syntax::Stmt const& statement, syntax::For const& loop);
    /// Adds the checks behind a `for`: those of each `invariant` that does not name the element.
    void addChecksBehind(std::vector<ExprId>& statements, syntax::For const& loop);
    /// @param values What an arm or a round of a loop finishes. Its names are bound already.
    [[nodiscard]] std::vector<typedtree::LocalCleanup> cleanupOf(std::span<FinishedValue const> values);

    /// A block that is being lowered.
    struct OpenBlock
    {
        std::vector<std::vector<ExprId>> statements;  ///< Those of the tree for each one of the source.
        std::deque<GenericGroup> groups;              ///< Its generic definitions.
        std::vector<typedtree::LocalCleanup> cleanup; ///< What is closed at its end.

        /// Adds to what the current statement of the source becomes.
        void add(ExprId statement) { statements.back().push_back(statement); }
    };

    template <typename Node>
    void local(syntax::Stmt const& statement, Node const& node, OpenBlock& block)
    {
        if (auto const lowered = std::optional<ExprId> { this->statement(statement, node) })
            block.add(*lowered);
    }

    void local(syntax::Stmt const& statement, syntax::ExprStmt const& node, OpenBlock& block);
    void local(syntax::Stmt const& statement, syntax::Let const& let, OpenBlock& block);
    /// @return The local that has the value.
    LocalId letValue(syntax::Let const& let,
                     syntax::Binding const& binding,
                     SourceRange range,
                     OpenBlock& block);
    /// @return The local that has the whole value.
    LocalId letParts(syntax::Let const& let,
                     syntax::Binding const& binding,
                     SourceRange range,
                     OpenBlock& block);
    /// @return Whether a last statement of a block becomes nothing: a clause, or a generic definition, which
    ///         nobody can use there.
    [[nodiscard]] bool leavesNothing(syntax::Stmt const& last) const;
    /// @return The type variables that definitions have of their own.
    [[nodiscard]] std::set<uint32_t> variablesOf(std::span<syntax::Binding const> bindings) const;
    /// @return Whether the definitions are generic; their copies are made at the end of the block.
    [[nodiscard]] bool deferGeneric(std::span<syntax::Binding const> bindings,
                                    SourceRange range,
                                    syntax::Recursion recursion,
                                    OpenBlock& block);
    /// Finds out which variables of a group are the same, from the uses of its names inside of it.
    void relateVariables(GenericGroup& group) const;
    /// Lowers the copies of a generic definition that are needed.
    [[nodiscard]] std::vector<ExprId> copiesOf(GenericGroup& group);
    /// Replaces the variables of a group. @return What leaveCopy() needs.
    [[nodiscard]] Replacement enterCopy(GenericGroup const& group, std::span<TypeId const> arguments);

    void leaveCopy(Replacement outside) { _body.replacement = std::move(outside); }

    /// @return The local that one use of a generic definition stands for; nothing if there are too many.
    [[nodiscard]] std::optional<LocalId> copyFor(syntax::Expr const& use, GenericName const& name);
    [[nodiscard]] ExprId letRec(std::span<syntax::Binding const> bindings,
                                std::span<LocalId const> locals,
                                SourceRange range);
    /// Lowers the right side of an assignment, with checks of the conditions in the type of the variable.
    /// @param clauses Those of its definition; null if it has none.
    [[nodiscard]] ExprId assignedValue(ExprId value, syntax::Clauses const* clauses, SourceRange range);
    /// Notes in front of each round, or behind the loop, what is known of the variables that a loop assigns
    /// to: each assignment has looked at the conditions in their types.
    void addKnownOfVariables(std::vector<ExprId>& statements, syntax::Stmt const& loop);
    /// @param value What a name at the top level holds.
    /// @param info What is known of that name.
    /// @return The value; of a variable with what is known of it, as addKnownOfVariables() does it. Anything
    ///         that is called can assign to it, so each use notes that anew.
    [[nodiscard]] ExprId withKnown(ExprId value, TopLevelInfo const& info);
    /// @return Whether a condition gives the same whenever it is looked at, for the same `self`.
    [[nodiscard]] bool isLasting(syntax::Expr const& condition) const;
    /// Lowers what stands behind the `=`, as a lambda if there are parameters.
    [[nodiscard]] ExprId rightSide(syntax::Binding const& binding);
    [[nodiscard]] LocalId bindDefinition(syntax::Binding const& binding, bool isMutable);

    ExprId statement(syntax::Stmt const& statement, syntax::While const& loop);
    ExprId statement(syntax::Stmt const& statement, syntax::For const& loop);

    /// What a loop goes over.
    struct LoopHead
    {
        syntax::Pattern const& pattern; ///< What each element is bound to.
        syntax::Expr const& source;     ///< Where the elements come from.
        SourceRange bodyRange;          ///< The place of the body.
    };

    /// Lowers a loop over numbers, a list or a sequence.
    /// @param place The place of the loop.
    /// @param lowerBody Lowers the body; the names of the pattern are there while it runs.
    [[nodiscard]] ExprId loopOver(LoopHead const& head,
                                  SourceRange place,
                                  std::function<ExprId()> const& lowerBody);
    ExprId statement(syntax::Stmt const& statement, syntax::Break const& node);
    ExprId statement(syntax::Stmt const& statement, syntax::Continue const& node);
    /// Those that are nothing when the program runs.
    std::nullopt_t statement(syntax::Stmt const& statement, syntax::ImportStmt const& node);
    std::nullopt_t statement(syntax::Stmt const& statement, syntax::OpenStmt const& node);
    ExprId statement(syntax::Stmt const& statement, syntax::Assert const& node);
    ExprId statement(syntax::Stmt const& statement, syntax::Assume const& node);
    std::nullopt_t statement(syntax::Stmt const& statement, syntax::TypeDecl const& type);
    std::nullopt_t statement(syntax::Stmt const& statement, syntax::ModuleDecl const& node);
    std::nullopt_t statement(syntax::Stmt const& statement, syntax::ErrorStmt const& node);

    // }}}
    // {{{ LowererSequence.cpp: what runs later, and comprehensions

    /// What a `lazy` or `seq` consists of.
    struct Deferred
    {
        std::vector<LocalId> captures; ///< The locals from outside that the body uses.
        ExprId body {};                ///< What runs later.
    };

    /// Lowers what runs later. What is left out in it is noted at the function around it.
    [[nodiscard]] Deferred deferred(std::function<ExprId()> const& lowerBody);
    ExprId visit(syntax::Expr const& expr, syntax::Lazy const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::Seq const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::Comprehension const& node, Position position);
    ExprId statement(syntax::Stmt const& statement, syntax::Yield const& node);
    /// Lowers the loops of a comprehension.
    /// @param generators Those that are left, the outermost first.
    /// @param place The place of the comprehension.
    /// @param lowerBody Lowers what the innermost loop does.
    [[nodiscard]] ExprId loopsOver(std::span<syntax::Generator const> generators,
                                   SourceRange place,
                                   std::function<ExprId()> const& lowerBody);

    // }}}
    // {{{ LowererProperty.cpp: properties

    std::nullopt_t statement(syntax::Stmt const& statement, syntax::PropertyDecl const& property);
    /// @return The name of a function or value of this file in the tree.
    [[nodiscard]] static std::string nameInTree(ResolvedBinding const& binding);
    /// @return Whether a name stands for a half of a property. For one of another module, whether it is a
    ///         property at all: how it is used tells which half.
    [[nodiscard]] bool isProperty(Target const& target, syntax::AccessorKind half) const;
    [[nodiscard]] ExprId readProperty(syntax::Expr const& name, Target const& target, Position position);
    /// @param expr The whole assignment.
    [[nodiscard]] ExprId writeProperty(syntax::Expr const& expr,
                                       Target const& target,
                                       syntax::Expr const& value,
                                       Position position);
    /// Calls the function behind a half of a property.
    [[nodiscard]] ExprId callAccessor(Target const& target,
                                      syntax::AccessorKind half,
                                      ExprId argument,
                                      TypeId type,
                                      SourceRange range,
                                      Position position);

    // }}}
    // {{{ LowererFunction.cpp: functions and patterns

    /// Parameters with their locals, and the patterns that take them apart.
    struct Parameters
    {
        struct Part
        {
            LocalId local {};     ///< The parameter.
            TypeId type {};       ///< Its type.
            PatternId pattern {}; ///< The pattern.
            SourceRange range;    ///< The place of the pattern.
        };

        /// A parameter with `mut`, which the function works on in a variable of its own.
        struct Lent
        {
            LocalId cell {};                ///< The parameter, a `ref`.
            LocalId variable {};            ///< The variable.
            syntax::Pattern const* name {}; ///< Its name.
        };

        std::vector<typedtree::Param> params;
        std::vector<Part> parts;
        std::vector<Lent> lent;
    };

    /// @return How many parameters stand in front of a `...rest`; nothing if there is none.
    [[nodiscard]] static std::optional<uint32_t> fixedArgumentsOf(
        std::span<syntax::Parameter const> parameters);
    [[nodiscard]] Parameters bindParameters(std::span<syntax::Parameter const> parameters);
    /// Lowers the body of a function, with a `match` for each parameter that is taken apart.
    /// @param result The type of the result.
    [[nodiscard]] ExprId functionBody(Parameters const& parameters,
                                      FunctionParts const& function,
                                      TypeId result);
    /// @return The body between the checks of its clauses.
    [[nodiscard]] ExprId betweenClauses(FunctionParts const& function, TypeId result, Position position);

    // }}}
    // {{{ LowererLending.cpp: values that are lent for a change

    /// An argument with `mut`.
    struct LentArgument
    {
        syntax::Expr const* place {}; ///< The name or field that gets the new value.
        LocalId cell {};              ///< The `ref` that the function gets.
        ExprId initial {};            ///< The value in front of the call.
    };

    /// When a condition of a changed record is checked.
    enum class FieldCheck : uint8_t
    {
        Later, ///< Not here, since another part of it changes, too.
        Now,
    };

    /// Lowers an argument with `mut`. The call around it writes the new value back, see withLent().
    [[nodiscard]] ExprId lend(syntax::Expr const& place);
    /// @param arguments What a call lends.
    /// @param call The call.
    /// @return It, with the cells in front of it, and the new values written behind it.
    [[nodiscard]] ExprId withLent(std::span<LentArgument const> arguments, ExprId call);
    /// Assigns to a local variable.
    [[nodiscard]] ExprId assignLocal(LocalId local, ExprId value, SourceRange range);
    /// Gives a name, or a field of what a name has, another value.
    [[nodiscard]] ExprId store(syntax::Expr const& place, ExprId value, FieldCheck check, SourceRange range);
    /// Computes what `old` stands for in the promises of a function, in front of its body.
    /// @param statements Receives that.
    void addOldValues(std::vector<ExprId>& statements, syntax::Clauses const* clauses);
    /// Lowers a body in which the parameters with `mut` are variables, and gives the new values back behind
    /// it.
    [[nodiscard]] ExprId givingBack(Parameters const& parameters,
                                    FunctionParts const& function,
                                    TypeId result,
                                    std::function<ExprId(Position)> const& lowerBody);

    // }}}
    // {{{ LowererOwners.cpp: names that finish their value at their end, see OwnerEnds

    /// What tells while the program runs whether a name still has its value: a `bool`.
    using Flag = std::variant<LocalRef, TopLevelRef>;

    /// @return Whether a name finishes its value at its end; nothing if it does not.
    [[nodiscard]] std::optional<OwnerEnds::Holds> endOf(syntax::Pattern const& name) const;
    /// Makes the flag of a local name.
    /// @param statements Receives the statement that defines it.
    /// @return It; nothing if the name always has its value at its end.
    std::optional<LocalId> addFlag(syntax::Pattern const& name, std::vector<ExprId>& statements);
    /// The same for a name at the top level.
    std::optional<typedtree::BindingId> addTopFlag(syntax::Pattern const& name);
    /// @return A statement that says whether a name has its value from now on.
    [[nodiscard]] ExprId setFlag(Flag const& flag, bool hasValue, SourceRange range);
    /// Gives the value of an expression on, after which its name does not have it any more.
    [[nodiscard]] ExprId handedOver(syntax::Expr const& expr, syntax::NodeId name, ExprId value);
    /// @return What closes a value of a type that ends without a word; nothing for all others.
    [[nodiscard]] std::optional<typedtree::Target> endingOf(TypeId type);
    /// Lowers a part of something that is made only when all parts are there, such as an argument. If it
    /// hands a name over, the name keeps its value until then, see protect().
    [[nodiscard]] ExprId lowerPart(syntax::Expr const& expr);

    /// What is computed in front of something that takes values over.
    struct Protected
    {
        std::vector<ExprId> before;
        std::vector<typedtree::LocalCleanup> cleanup;
    };

    /// @return Whether a value stands in a name or in a field of one, so that somebody else already closes
    /// it.
    [[nodiscard]] bool hasOwner(ExprId value) const;

    /// Makes sure that somebody closes each of several values if computing a later one fails.
    /// @param values The values, as they are computed; replaced by names if necessary.
    void protect(std::span<ExprId*> values, Protected& result);
    /// Puts what is computed in front of an expression there.
    [[nodiscard]] ExprId behind(Protected before, ExprId last);
    /// Lowers the parts of something, and makes it of them.
    [[nodiscard]] ExprId gathered(std::span<syntax::Expr const* const> parts,
                                  std::function<ExprId(std::vector<ExprId>)> const& make);
    /// Finishes the old value of a name in front of an assignment.
    /// @param assign Makes the assignment from the new value.
    [[nodiscard]] ExprId replacing(syntax::Expr const& expr,
                                   syntax::Expr const& name,
                                   syntax::NodeId pattern,
                                   ExprId value,
                                   std::function<ExprId(ExprId)> const& assign);
    /// Lowers a body, and finishes the names behind it that still have their value then.
    /// @param names Those that exist already, such as parameters.
    /// @param lowerBody Lowers it, when the names have their values.
    [[nodiscard]] ExprId finishing(std::span<syntax::Pattern const* const> names,
                                   TypeId result,
                                   SourceRange range,
                                   Position position,
                                   std::function<ExprId(Position)> const& lowerBody);
    /// @return Code that stops the program if a condition does not hold.
    [[nodiscard]] ExprId checkOf(syntax::Expr const& condition, typedtree::MarkKind kind, SourceRange range);
    /// Adds the checks of all clauses of a kind.
    void addChecks(std::vector<ExprId>& statements, syntax::Clauses const& clauses, syntax::ClauseKind kind);
    /// Adds what a proof needs to know about each `decreases` that is a number, or a tuple of numbers.
    void addMeasures(std::vector<ExprId>& statements, syntax::Clauses const& clauses);
    /// Adds the checks of each `ensures`.
    /// @param local What `result` is there.
    void addPromises(std::vector<ExprId>& statements, syntax::Clauses const& clauses, LocalId local);
    /// @return Code that stops the program if a condition does not hold.
    [[nodiscard]] ExprId checkThat(ExprId holds, typedtree::MarkKind kind, SourceRange range);

    /// @return The function for a condition, whether or not the type depends on values; nothing if there is
    ///         none, or if it stands below this place.
    [[nodiscard]] std::optional<ConditionFunction> conditionFunction(std::string const& module,
                                                                     std::string_view type);
    /// @param values One for each parameter of the function.
    [[nodiscard]] ExprId holdsFor(ConditionFunction const& condition,
                                  std::vector<ExprId> values,
                                  SourceRange range);
    /// Calls a function that has a condition for what it gets, which is checked first.
    /// @param arguments The function, and at least as many as the condition is about.
    [[nodiscard]] ExprId checkedCall(ConditionFunction const& needs,
                                     std::vector<ExprId> arguments,
                                     TypeId type,
                                     SourceRange range,
                                     Position position);
    /// @param argument What a known function gets for a parameter that is a function itself.
    /// @param condition What that function makes sure of when it calls it.
    /// @return The same, with a note of the condition for the prover.
    [[nodiscard]] ExprId relyingOn(ConditionFunction const& condition, ExprId argument);
    /// @return The call of a function of the top level that is given as a value; nothing if it is anything
    ///         else, or has another number of parameters.
    [[nodiscard]] std::optional<typedtree::ExprKind> directCallOf(typedtree::ExprKind const& function,
                                                                  uint32_t arguments) const;
    /// Does so for all arguments of a call.
    void relyOnCallee(typedtree::Target const& callee, std::span<ExprId> arguments);
    /// Notes where the value parameters in the type of a parameter come from.
    /// @param local The parameter.
    void addValues(syntax::Parameter const& parameter, LocalId local);
    /// @return The function for the condition of a type; nothing if it has none, or none that can be used
    /// here:
    ///         only what stands behind the type can.
    ///         One that depends on values is not among them, see conditionFunction().
    [[nodiscard]] std::optional<typedtree::Target> conditionOf(std::string const& module,
                                                               std::string_view type);
    /// @return The same for a type as it is written. Nothing for one with arguments.
    [[nodiscard]] std::optional<typedtree::Target> conditionOf(syntax::TypeExpr const* type);
    /// @return A call of such a function.
    [[nodiscard]] ExprId fulfils(ExprId value,
                                 typedtree::Target const& condition,
                                 std::vector<TypeId> typeArguments,
                                 SourceRange range);
    /// @return A value of a type with a condition, behind the check of that.
    [[nodiscard]] ExprId checkedValue(ExprId value,
                                      typedtree::Target const& condition,
                                      std::vector<TypeId> const& typeArguments,
                                      SourceRange range);
    /// @return A new record or case, behind the check of the condition of its type, if that has one.
    [[nodiscard]] ExprId checkedNew(ExprId value);
    /// @param type The type of a new record or case.
    /// @param statements Receives its parts, and the checks of the conditions in their types; nothing if
    /// there are no
    ///                   such conditions.
    /// @return The value made of these parts.
    [[nodiscard]] ExprId withCheckedParts(ExprId value,
                                          typedtree::NamedType const& type,
                                          std::vector<ExprId>& statements);
    /// Adds what the written type of a local says about its value. Whoever has made the value has checked
    /// that.
    /// @param type Null if not written.
    void addKnown(std::vector<ExprId>& statements, syntax::TypeExpr const* type, LocalId local);
    /// Does the same for the names in a pattern, by the types that were found for them, as for `p` in `Some
    /// p` if the value is an `option<Port>`.
    /// @param pattern One whose names are bound.
    void addKnown(std::vector<ExprId>& statements, syntax::Pattern const& pattern);
    /// @param pattern One whose names are bound.
    /// @return An expression behind what the types of the names say, or itself if that is nothing.
    [[nodiscard]] ExprId behindKnown(syntax::Pattern const& pattern, ExprId value);
    /// @param node The expression or pattern that the value is of.
    /// @return The value with what its type says about it, or itself if that is nothing.
    [[nodiscard]] ExprId withKnown(ExprId value, syntax::NodeId node);
    /// @param condition What is known of a value; nothing if that is nothing.
    /// @return The value, with a note of it for the prover.
    [[nodiscard]] ExprId knownValue(ExprId value, std::optional<typedtree::Target> const& condition);
    /// @return The function for the condition in the type of an expression or pattern, if it has one.
    [[nodiscard]] std::optional<typedtree::Target> conditionAt(syntax::NodeId node);
    /// @return A number of a type that is its own, as `bigint` if the other one has another type.
    [[nodiscard]] std::pair<ExprId, ExprId> sameNumbers(ExprId left, ExprId right, TypeId computed);
    /// Takes a value apart: a `match` with one arm.
    [[nodiscard]] ExprId takeApart(ExprId value, PatternId pattern, ExprId body, SourceRange range);
    /// Lowers a lambda. Its frame is there while the function `body` runs.
    [[nodiscard]] ExprId lambda(
        TypeId type,
        SourceRange range,
        std::function<std::pair<std::vector<typedtree::Param>, ExprId>()> const& body);
    [[nodiscard]] ExprId lambda(FunctionParts const& function, TypeId type, SourceRange range);

    /// Which names of a pattern get a local, and the locals of those that are not locals in the source.
    struct PatternNames
    {
        /// Whether the names get locals of their own, which are only used to pass the values on.
        bool areCopies = false;
        std::optional<std::string_view> only; ///< If set, all other names are left out.
        std::vector<std::pair<syntax::Pattern const*, LocalId>> copies; ///< Each name with its local.
        /// The local of each name so far. The alternatives of a pattern give the same names.
        std::map<std::string_view, LocalId> locals;
    };

    [[nodiscard]] PatternId pattern(syntax::Pattern const& pattern, PatternNames& names);

    [[nodiscard]] PatternId pattern(syntax::Pattern const& pattern)
    {
        auto names = PatternNames {};
        return this->pattern(pattern, names);
    }

    [[nodiscard]] PatternId addPattern(typedtree::PatternKind kind,
                                       TypeId type,
                                       SourceRange range,
                                       std::vector<PatternId> children = {});
    [[nodiscard]] PatternId addPattern(typedtree::PatternKind kind,
                                       syntax::Pattern const& pattern,
                                       std::vector<PatternId> children = {});
    [[nodiscard]] PatternId wildcardAt(TypeId type, SourceRange range);
    /// @return A pattern that gives a value to a local without a name.
    [[nodiscard]] PatternId bindingOf(LocalId local, SourceRange range);
    /// @return The patterns of parts, each with its own local.
    [[nodiscard]] std::vector<PatternId> allPatterns(std::span<syntax::PatternPtr const> patterns,
                                                     PatternNames& names);
    /// @return The names that a pattern defines, each once.
    [[nodiscard]] static std::vector<syntax::Pattern const*> namesOf(syntax::Pattern const& pattern);
    /// @return Whether a pattern that always fits does anything.
    [[nodiscard]] static bool hasNames(syntax::Pattern const& pattern);
    PatternId visit(syntax::Pattern const& pattern, syntax::WildcardPattern const& node, PatternNames& names);
    PatternId visit(syntax::Pattern const& pattern, syntax::NamePattern const& node, PatternNames& names);
    PatternId visit(syntax::Pattern const& pattern, syntax::LiteralPattern const& node, PatternNames& names);
    PatternId visit(syntax::Pattern const& pattern, syntax::TuplePattern const& node, PatternNames& names);
    PatternId visit(syntax::Pattern const& pattern,
                    syntax::ConstructorPattern const& node,
                    PatternNames& names);
    PatternId visit(syntax::Pattern const& pattern, syntax::ListPattern const& node, PatternNames& names);
    PatternId visit(syntax::Pattern const& pattern, syntax::ConsPattern const& node, PatternNames& names);
    PatternId visit(syntax::Pattern const& pattern, syntax::RecordPattern const& node, PatternNames& names);
    PatternId visit(syntax::Pattern const& pattern, syntax::OrPattern const& node, PatternNames& names);
    PatternId visit(syntax::Pattern const& pattern, syntax::AsPattern const& node, PatternNames& names);
    PatternId visit(syntax::Pattern const& pattern, syntax::ErrorPattern const& node, PatternNames& names);
    /// @return The local that a name of a pattern gets, or nothing if the name is left out.
    [[nodiscard]] std::optional<LocalId> localFor(syntax::Pattern const& name, PatternNames& names);

    // }}}
    // {{{ LowererExpr.cpp: expressions

    [[nodiscard]] ExprId lower(syntax::Expr const& expr, Position position = Position::Inner);
    [[nodiscard]] std::vector<ExprId> lowerAll(std::span<syntax::ExprPtr const> exprs);

    ExprId visit(syntax::Expr const& expr, syntax::NumberLit const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::StringLit const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::BoolLit const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::UnitLit const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::Name const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::BuiltinName const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::ValueParameter const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::ValueFulfils const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::Placeholder const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::PlaceholderLambda const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::Paren const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::Tuple const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::List const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::Range const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::Interpolation const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::Unary const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::Binary const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::Call const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::Index const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::Field const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::Lambda const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::If const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::Match const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::Record const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::Update const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::LetIn const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::Block const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::Unreachable const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::ErrorExpr const& node, Position position);

    [[nodiscard]] ExprId rangeCall(syntax::Range const& node,
                                   TypeId type,
                                   SourceRange range,
                                   Position position);
    /// Reads something behind a `.` that is no function.
    /// @param value The value in front of it.
    /// @param type The type of what is read.
    [[nodiscard]] ExprId member(ExprId value, std::string const& name, TypeId type, SourceRange range);
    /// @return The number of a part of a tuple, as in `.0` or `.fst`.
    [[nodiscard]] static std::size_t tupleIndex(std::string_view name);
    [[nodiscard]] ExprId tuplePart(ExprId value, std::string_view name, SourceRange range);
    [[nodiscard]] std::vector<typedtree::Arm> armsOf(std::span<syntax::Arm const> arms, Position position);

    /// Lowers the values of fields, and makes something of them and their names.
    /// @param base What is computed in front of them; null if there is nothing.
    [[nodiscard]] ExprId withFields(
        syntax::Expr const* base,
        std::span<syntax::FieldInit const> fields,
        std::function<ExprId(std::vector<std::string>, std::vector<ExprId>)> const& make);

    // }}}
    // {{{ LowererWrapped.cpp: options and results

    /// Which case of an option or result is meant.
    enum class WrappedCase : uint8_t
    {
        Value, ///< `Some` or `Ok`
        Other, ///< `None` or `Error`
    };

    /// @return Whether a type is an option or result.
    [[nodiscard]] bool isWrapped(TypeId type) const;
    [[nodiscard]] static std::string_view nameOf(WrappedCase which, bool isOption);
    /// @return The type of what a case holds; nothing for `None`.
    [[nodiscard]] std::optional<TypeId> contentOf(TypeId wrapped, WrappedCase which) const;
    /// @param local Receives what the case holds, if it is of interest.
    [[nodiscard]] PatternId casePattern(TypeId wrapped,
                                        WrappedCase which,
                                        std::optional<LocalId> local,
                                        SourceRange range);

    /// Calls something while a `?` in it leads to a new place.
    template <typename Work>
    auto within(Exit exit, Work const& work)
    {
        _body.exits.push_back(exit);
        auto result = work();
        _body.exits.pop_back();
        return result;
    }

    /// Takes the value out of an option or result. `None` or `Error` leaves for the innermost exit.
    [[nodiscard]] ExprId valueOrExit(ExprId wrapped, SourceRange range);
    ExprId visit(syntax::Expr const& expr, syntax::TryWith const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::TryFinally const& node, Position position);
    [[nodiscard]] ExprId optionalField(syntax::Expr const& expr,
                                       syntax::Field const& node,
                                       Position position);
    /// @param base The type of the value in front of the `?.`, without the option.
    /// @return Whether what stands behind a `?.` is an option itself.
    [[nodiscard]] bool isOptionMember(syntax::Expr const& expr, syntax::Field const& node, TypeId base);
    /// @return The type of a function as it is declared, with its variables.
    [[nodiscard]] TypeId declaredTypeOf(Target const& function);
    /// @return A declared type with type arguments for its variables.
    [[nodiscard]] TypeId instantiated(TypeId type, std::span<TypeId const> arguments);
    /// @return `.isSome` and the like.
    [[nodiscard]] ExprId caseTest(ExprId value, std::string_view name, SourceRange range);
    [[nodiscard]] static bool isCaseTest(std::string_view name);

    // }}}
    // {{{ LowererCommand.cpp: commands

    struct Pipeline;
    struct Operand;
    struct StagePlan;
    struct CommandPlan;
    ExprId visit(syntax::Expr const& expr, syntax::CommandExpr const& node, Position position);
    ExprId visit(syntax::Expr const& expr, syntax::WordList const& node, Position position);
    /// Lowers the stages from one on. A function among them divides them into several nodes `command`.
    /// @param input What the first of them reads, if a function computes it.
    [[nodiscard]] ExprId stagesFrom(Pipeline& pipeline,
                                    std::size_t first,
                                    std::optional<typedtree::CommandInput> input);
    /// Lowers some stages without functions.
    [[nodiscard]] ExprId command(Pipeline& pipeline,
                                 std::span<syntax::Stage const> stages,
                                 std::optional<typedtree::CommandInput> input,
                                 typedtree::CommandMode mode,
                                 TypeId type);
    [[nodiscard]] ExprId callStage(syntax::FunctionStage const& stage, ExprId text);
    [[nodiscard]] ExprId withLineEnd(ExprId text, SourceRange range);
    /// @return A value as a text.
    [[nodiscard]] ExprId textOf(syntax::Expr const& expr);
    [[nodiscard]] Operand operandOf(syntax::CommandArgument const& argument);
    /// Makes the arguments of an operand from its words.
    void assemble(Operand& operand);
    /// Marks an argument of a built-in command as data if the program computes it.
    /// @param operand An operand with its parts.
    /// @param index The number of the part.
    /// @return The part, with a call of `Command.data` or `Command.dataWords` around its value if it is data.
    [[nodiscard]] typedtree::CommandArgument forBuiltinCommand(Operand const& operand, std::size_t index);
    /// Moves what has to be computed before the command, so that each thing is computed once and in the
    /// order in which it is written.
    void arrange(CommandPlan& plan, std::vector<ExprId>& before);
    /// Lowers the operands of some stages without functions.
    [[nodiscard]] CommandPlan planOf(Pipeline& pipeline,
                                     std::span<syntax::Stage const> stages,
                                     std::optional<typedtree::CommandInput> const& input);
    /// @return Another node for an expression without parts that can be computed at any time.
    [[nodiscard]] ExprId again(ExprId constant);
    [[nodiscard]] TypeId resultWithError(TypeId ok);

    // }}}
    // {{{ LowererOperator.cpp: operators

    struct OperatorInfo;
    [[nodiscard]] static std::span<OperatorInfo const> operators();

    ExprId arithmetic(syntax::Expr const& expr, syntax::Binary const& node, Position position);
    ExprId comparison(syntax::Expr const& expr, syntax::Binary const& node, Position position);
    ExprId logic(syntax::Expr const& expr, syntax::Binary const& node, Position position);
    ExprId assign(syntax::Expr const& expr, syntax::Binary const& node, Position position);
    /// @return Whether later commands can assign to a value of an earlier one.
    [[nodiscard]] bool isMutable(ImportRef const& target) const;
    /// Assigns to a variable of an earlier command.
    [[nodiscard]] ExprId assignToEarlier(syntax::Expr const& expr,
                                         syntax::Binary const& node,
                                         ImportRef const& target,
                                         Position position);
    ExprId pipe(syntax::Expr const& expr, syntax::Binary const& node, Position position);
    ExprId compose(syntax::Expr const& expr, syntax::Binary const& node, Position position);
    ExprId cons(syntax::Expr const& expr, syntax::Binary const& node, Position position);
    ExprId append(syntax::Expr const& expr, syntax::Binary const& node, Position position);
    ExprId defaultValue(syntax::Expr const& expr, syntax::Binary const& node, Position position);

    // }}}
    // {{{ LowererPrompt.cpp: what only the prompt and its files have

    /// Reads or sets a property of the shell.
    /// @param type The type of its value.
    /// @param value What is assigned to it; nothing to read it.
    [[nodiscard]] ExprId property(ShellProperty const& property,
                                  TypeId type,
                                  std::optional<ExprId> value,
                                  SourceRange range);

    // }}}
    // {{{ LowererCall.cpp: calls

    /// What is called.
    enum class CallKind : uint8_t
    {
        Direct,   ///< A known function; a call with too few arguments is a `partial`.
        Marked,   ///< A built-in with marks, of which there are only full calls.
        NewRef,   ///< `ref`
        Convert,  ///< A number type.
        Case,     ///< A case that holds something; several values are given as one tuple.
        Same,     ///< The name of a type with a condition that is not checked: the value stays as it is.
        Later,    ///< The same for one that depends on values: it is checked where these are written.
        Checked,  ///< The name of a type with a condition: the value stays as it is if it fulfils that.
        Try,      ///< `tryPort` for such a type `Port`: an option.
        Indirect, ///< The value of an expression.
    };

    /// A value for a parameter. For CallKind::Indirect, slot 0 is the function itself.
    struct Given
    {
        ExprId value {};
        std::size_t slot = 0;
    };

    /// A function with some of its arguments, not called yet.
    struct Application
    {
        CallKind kind {}; ///< What is called.
        /// For Direct and Marked the function, for Checked and Try that of the condition.
        typedtree::Target target;
        std::vector<TypeId> typeArguments;      ///< For the target.
        std::size_t arity = 0;                  ///< How many slots a full call has at least.
        TypeId type {};                         ///< The type of the function without the value before a `.`.
        std::optional<std::size_t> receiver;    ///< The slot of the value before a `.`.
        std::optional<uint32_t> fixedArguments; ///< See TopLevelInfo.
        std::string caseName;                   ///< For Case: its name.
        std::size_t caseParts = 0;              ///< For Case: how many values it holds.
        SourceRange range;                      ///< The place of the function.
        std::vector<Given> given;               ///< What is given, in the order in which it is computed.
        std::size_t next = 0;                   ///< The number of arguments, without that before a `.`.
        /// For Indirect: the condition for what the function gets; nothing if it has none.
        std::optional<ConditionFunction> needs = std::nullopt;
    };

    /// Takes those out of the lent arguments that a call gets.
    [[nodiscard]] std::vector<LentArgument> takeLent(std::span<Given const> given);
    /// @return An expression as a function, with the arguments that it has if it is a call.
    [[nodiscard]] Application applicationOf(syntax::Expr const& expr);
    /// @return An expression as a function without arguments.
    [[nodiscard]] Application functionOf(syntax::Expr const& expr);
    /// @return A function that is written like a field, with the value in front of the `.`
    [[nodiscard]] Application functionOf(syntax::Expr const& expr, MemberUse const& member, ExprId value);
    /// @param expr The name, which also has the type arguments.
    [[nodiscard]] Application functionOf(syntax::Expr const& expr, Target const& target);
    /// @return The value of an expression as a function without arguments.
    [[nodiscard]] Application applicationOfValue(ExprId value);
    /// Adds the next argument.
    static void give(Application& application, ExprId argument);
    /// Calls the function, or makes a function if arguments are missing.
    [[nodiscard]] ExprId finish(Application application, TypeId type, SourceRange range, Position position);
    /// @param arguments Those of the first slots; for CallKind::Indirect with the function in front.
    [[nodiscard]] ExprId call(Application const& application,
                              std::vector<ExprId> arguments,
                              TypeId type,
                              SourceRange range,
                              Position position);
    /// @param arguments As many as the function has parameters.
    [[nodiscard]] ExprId fullCall(Application const& application,
                                  std::vector<ExprId> arguments,
                                  TypeId type,
                                  SourceRange range,
                                  Position position);
    /// @return `Some` of a value, or `None` if it does not fulfil the condition of a type.
    [[nodiscard]] ExprId tryToMake(Application const& application,
                                   ExprId argument,
                                   TypeId type,
                                   SourceRange range);
    [[nodiscard]] ExprId makeCase(Application const& application,
                                  ExprId argument,
                                  TypeId type,
                                  SourceRange range);
    /// Makes a lambda for the arguments that are missing.
    [[nodiscard]] ExprId expand(Application const& application,
                                std::vector<std::optional<ExprId>> arguments,
                                TypeId type,
                                SourceRange range,
                                std::vector<ExprId>& before);
    /// @return A text as it is, and any other value as a text.
    [[nodiscard]] ExprId toText(ExprId value, SourceRange range, Position position);
    [[nodiscard]] ExprId callBuiltin(CalledFunction function,
                                     std::vector<TypeId> typeArguments,
                                     std::vector<ExprId> arguments,
                                     TypeId type,
                                     SourceRange range,
                                     Position position);

    /// @return The locals that an expression uses, if it does not matter when and how often it is computed.
    [[nodiscard]] std::optional<std::vector<LocalId>> usesOfConstant(ExprId expr) const;
    /// Moves an expression into a `let` in front, unless it does not matter when it is computed.
    void computeBefore(ExprId& expr, std::vector<ExprId>& before);
    /// Moves expressions in front, so that all are computed in the order in which they are given although
    /// their slots have another one.
    void keepOrder(std::span<Given> given, std::vector<ExprId>& before);
    /// Notes the locals of an expression that was made outside of the current lambda.
    void noteUses(ExprId expr);
    [[nodiscard]] ExprId behind(std::vector<ExprId> before, ExprId last);

    // }}}

    TypedFile const& _file;
    Ownership const& _ownership;
    SessionPart const* _part; ///< Null for a file.
    Promises _promises;
    Diagnostics& _diagnostics;
    ModuleExports const& _imported;
    typedtree::Tree _tree;
    TreeDeclarations _declarations;
    /// The functions that liftConditions() has added to the file, by their names; nothing before one is
    /// looked for.
    std::optional<std::map<std::string, typedtree::BindingId, std::less<>>> _conditionBindings;
    TreeUses _uses;
    std::map<std::string, TypeConditions>
        _conditions; ///< Those of the types of the file, by the name in the tree.
    TypeId _unit;
    std::vector<TopLevelInfo> _topLevel;             ///< By the number of the binding.
    Body _body;                                      ///< What the current function has.
    std::vector<LocalId> _placeholders;              ///< What `_` stands for, the innermost last.
    std::vector<ExprId> _main;                       ///< The statements of `main` so far.
    std::vector<typedtree::BindingCleanup> _cleanup; ///< What is closed at the end of `main`.
    std::unordered_map<syntax::NodeId, LocalId>
        _oldValues; ///< What each call of `old` in a promise stands for.
    std::unordered_map<ExprId, LentArgument>
        _lent;                                 ///< The lent arguments of calls that are not finished yet.
    std::unordered_map<ExprId, Flag> _pending; ///< Values that are handed over once all others are computed.
    /// Values without a name that a call only looks at, see OwnerEnds::unnamed.
    std::set<ExprId> _unnamed;
    std::optional<syntax::NodeId> _partAtHand;       ///< The part that lowerPart() is at.
    std::unordered_map<syntax::NodeId, Flag> _flags; ///< By the pattern of the name.
    uint32_t _topFlagCount =
        0; ///< How many flags are at the top level. They stand behind all other values there.
    std::set<std::string_view> _reported; ///< What was reported as not supported.
    bool _isBroken = false;               ///< Whether an internal error was reported.
    std::optional<LocalId> _clauseResult; ///< What `result` or `self` is in the clause at hand.
    std::size_t _exprCount = 0;           ///< The number of expressions in the tree.
};

} // namespace endo::frontend
