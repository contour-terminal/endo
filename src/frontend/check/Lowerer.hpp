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
#include <frontend/check/ClosedResults.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/NotLowered.hpp>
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

/// Lowers one file. See Lowering.hpp.
class Lowerer
{
  public:
    /// @param file The file; must outlive this object.
    /// @param catalogue The built-in functions; must outlive this object.
    /// @param imported The modules that the file imports; must outlive this object.
    /// @param diagnostics Receives what is not supported yet; must outlive this object.
    /// @param part See lower(); must outlive this object.
    /// @param moduleName See lower().
    Lowerer(TypedFile const& file,
            Catalogue const& catalogue,
            ModuleExports const& imported,
            Diagnostics& diagnostics,
            SessionPart const* part,
            std::string moduleName);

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
    };

    /// What is known inside one function at the top level, or in `main`.
    struct Body
    {
        std::vector<LocalInfo> locals;                     ///< The locals of the tree, by their number.
        std::unordered_map<LocalId, LocalId> names;        ///< For locals of the source, that of the tree.
        std::unordered_map<LocalId, GenericName> generics; ///< The locals of the source that are generic.
        std::vector<Frame> frames; ///< The function and the lambdas around this place.
        std::vector<Exit> exits;   ///< The functions and `try`s around this place; none in `main`.
        uint32_t tryCount = 0;     ///< The number of `try`s so far.
        Replacement replacement;   ///< That of the current copy.
        /// The locals of the source whose value an arm gives on without closing it. It is still new.
        std::set<LocalId> givenOn;
    };

    // }}}
    // {{{ Lowerer.cpp: the tree, types and locals

    /// Adds an expression with the marks that it needs.
    ExprId add(typedtree::ExprKind kind, TypeId type, SourceRange range, std::vector<ExprId> children = {});
    [[nodiscard]] ExprId unitAt(SourceRange range);
    [[nodiscard]] TypeId primitive(typedtree::Primitive type);
    /// @return The type of an expression or pattern, in the current copy.
    [[nodiscard]] TypeId typeOf(syntax::NodeId node);

    [[nodiscard]] TypeId typeOf(syntax::Expr const& expr) { return typeOf(expr.id); }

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
    void closeAtEnd(syntax::Pattern const& target);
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
    /// What has arms.
    enum class ArmsOf : uint8_t
    {
        Match,
        Try,
    };

    /// Which arm it is, as far as it matters for what is not closed.
    enum class ArmPlace : uint8_t
    {
        First, ///< The first one of a `match`. It can get any value.
        Later, ///< Another one. The arms in front of it may have taken all that must be closed.
        Try,   ///< One of a `try`. It gets only what went wrong.
    };

    /// What happens to the new values of an arm behind its body.
    struct ArmEnd
    {
        std::vector<typedtree::LocalCleanup> cleanup; ///< How to close them, each once.
        std::set<LocalId> givenOn;                    ///< See Body::givenOn; for when the body is lowered.
    };

    /// Finds out what an arm closes, and reports what is wrong with that. A value that it only gives on is
    /// not closed; if that is possible, but not sure, it is an error.
    /// @param subject What the pattern takes apart.
    [[nodiscard]] ArmEnd endOf(syntax::Arm const& arm, syntax::Expr const& subject, ArmPlace place);

    /// What is known about the values in a pattern that must be closed.
    struct Closables
    {
        std::vector<typedtree::LocalCleanup> cleanup; ///< One name for each new value.
        /// For each name what its value belongs to; null if it is new. See ownerOf().
        std::map<LocalId, syntax::Expr const*> owners;

        /// A name whose value is new in one alternative and belongs to something in another.
        struct Mixed
        {
            syntax::Pattern const* name = nullptr;
            syntax::Expr const* owner = nullptr;
        };

        std::optional<Mixed> mixed; ///< The first such name.

        /// A new value that must be closed, as one alternative takes it.
        struct Value
        {
            std::vector<LocalId> locals; ///< Its names in the tree.
            /// The locals of the source that have it, also inside of something else, as r in `(Ok h) as r`.
            ClosedNames names;
        };

        std::vector<Value> values;

        /// A part of the pattern that takes a value which nothing closes, if there is one.
        struct Open
        {
            syntax::Pattern const* pattern = nullptr;
            syntax::Expr const* subject = nullptr; ///< What it takes apart.
            ClosedNames names;                     ///< See Value::names.
        };

        std::vector<Open> kept;    ///< The names of values that belong to something else, as far as is known.
        std::vector<Open> unnamed; ///< Each `_`, and each name for something that only holds such values.
        std::vector<LocalId> around; ///< The names of what is around the current part of the pattern.
    };

    /// @return A value of a pattern, as its arm can use it.
    [[nodiscard]] ArmValue armValueOf(Closables const& found, Closables::Value const& value);
    /// Reports what an arm gives out although it closes it.
    /// @param closed What the arm closes.
    /// @param canLeave Whether a path that gives the value on can be left early.
    /// @param close The function that closes it.
    void reportClosed(syntax::Expr const& body,
                      ClosedNames const& closed,
                      bool canLeave,
                      typedtree::Target const& close);
    /// Adds the values in a pattern that must be closed.
    void addClosables(syntax::Pattern const& pattern, syntax::Expr const& subject, Closables& found);

    /// What a type variable says about a value.
    enum class Variables : uint8_t
    {
        CanBeAnything,
        ComeFromOutside, ///< The value was given to the function whose type it is.
    };

    /// @param type A type whose declarations are in the tree.
    /// @return Whether a value of it can have one in it that must be closed, and that a pattern can take out.
    /// That
    ///         does not hold for a function.
    [[nodiscard]] bool canHoldClosable(TypeId type, Variables variables = Variables::CanBeAnything);
    /// @return The name, or the field or element of one, that the value of an expression or a part of it
    ///         belongs to, and that outlives the arms of a `match` on it; null if the value is new.
    [[nodiscard]] syntax::Expr const* ownerOf(syntax::Expr const& expr);
    /// @param kept An expression for which isKept() is true.
    /// @return The name in it that has the value; `_` is one too.
    [[nodiscard]] syntax::Expr const& rootOf(syntax::Expr const& kept) const;
    /// @param kept What ownerOf() found.
    /// @return The name in it that has the value.
    [[nodiscard]] std::string_view rootName(syntax::Expr const& kept) const;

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
    std::nullopt_t statement(syntax::Stmt const& statement, syntax::Assert const& node);
    std::nullopt_t statement(syntax::Stmt const& statement, syntax::Assume const& node);
    std::nullopt_t statement(syntax::Stmt const& statement, syntax::TypeDecl const& type);
    std::nullopt_t statement(syntax::Stmt const& statement, syntax::ModuleDecl const& node);
    std::nullopt_t statement(syntax::Stmt const& statement, syntax::ErrorStmt const& node);

    // }}}
    // {{{ LowererHandles.cpp: warnings about values that nothing closes

    /// @return Whether a function can give a value that must be closed and that was not given to it.
    [[nodiscard]] bool makesClosable(syntax::Expr const& function);
    /// @return Whether the value of an expression can have one in it that must be closed and that is new.
    [[nodiscard]] bool canBeNew(syntax::Expr const& expr);
    /// @return Whether a function closes what it is given.
    [[nodiscard]] bool isClosing(syntax::Expr const& function) const;
    /// @return Whether an arm closes a value itself, or gives it out.
    [[nodiscard]] bool isTakenCareOf(syntax::Expr const& body, ClosedNames const& names);
    /// @return The words for what to do with a value that nothing closes.
    [[nodiscard]] std::string hintFor(syntax::Expr const& value);
    [[nodiscard]] bool isClosable(TypeId type) const;
    /// Warns of what an arm takes and nothing closes.
    void warnOfArm(syntax::Arm const& arm, Closables const& found, ArmPlace place);
    /// Warns of a new value that is only given to a function, or read from. All in it has to be lowered.
    void warnOfUnclosed(syntax::Expr const& expr);
    /// Warns once for each place of the source.
    void warn(syntax::NodeId node, SourceRange range, std::string message, std::string hint);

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

        std::vector<typedtree::Param> params;
        std::vector<Part> parts;
    };

    /// @return How many parameters stand in front of a `...rest`; nothing if there is none.
    [[nodiscard]] static std::optional<uint32_t> fixedArgumentsOf(
        std::span<syntax::Parameter const> parameters);
    [[nodiscard]] Parameters bindParameters(std::span<syntax::Parameter const> parameters);
    /// Lowers the body of a function, with a `match` for each parameter that is taken apart.
    [[nodiscard]] ExprId functionBody(Parameters const& parameters, syntax::Expr const& body);
    /// Takes a value apart: a `match` with one arm.
    [[nodiscard]] ExprId takeApart(ExprId value, PatternId pattern, ExprId body, SourceRange range);
    /// Lowers a lambda. Its frame is there while the function `body` runs.
    [[nodiscard]] ExprId lambda(
        TypeId type,
        SourceRange range,
        std::function<std::pair<std::vector<typedtree::Param>, ExprId>()> const& body);
    [[nodiscard]] ExprId lambda(std::span<syntax::Parameter const> parameters,
                                syntax::Expr const& body,
                                TypeId type,
                                SourceRange range,
                                syntax::Binding const* definition,
                                syntax::TypePtr const& result);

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
    /// @param subject What the arms take apart; for a `try`, its body.
    [[nodiscard]] std::vector<typedtree::Arm> armsOf(std::span<syntax::Arm const> arms,
                                                     syntax::Expr const& subject,
                                                     ArmsOf whole,
                                                     Position position);

    /// The names and values of fields, as they are written.
    struct Fields
    {
        std::vector<std::string> names; ///< The names.
        std::vector<ExprId> values;     ///< The value of each one.
    };

    /// @param before What is computed before the values.
    [[nodiscard]] Fields fieldsOf(std::span<syntax::FieldInit const> fields, std::vector<ExprId> before = {});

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
        Same,     ///< The name of a type with a condition: the value stays as it is.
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
        CallKind kind {};                       ///< What is called.
        typedtree::Target target;               ///< For Direct and Marked: the function.
        std::vector<TypeId> typeArguments;      ///< For Direct and Marked.
        std::size_t arity = 0;                  ///< How many slots a full call has at least.
        TypeId type {};                         ///< The type of the function without the value before a `.`.
        std::optional<std::size_t> receiver;    ///< The slot of the value before a `.`.
        std::optional<uint32_t> fixedArguments; ///< See TopLevelInfo.
        std::string caseName;                   ///< For Case: its name.
        std::size_t caseParts = 0;              ///< For Case: how many values it holds.
        SourceRange range;                      ///< The place of the function.
        std::vector<Given> given;               ///< What is given, in the order in which it is computed.
        std::size_t next = 0;                   ///< The number of arguments, without that before a `.`.
    };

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
    [[nodiscard]] ExprId callBuiltin(std::string_view name,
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
    SessionPart const* _part; ///< Null for a file.
    Diagnostics& _diagnostics;
    ModuleExports const& _imported;
    typedtree::Tree _tree;
    TreeDeclarations _declarations;
    TreeUses _uses;
    std::map<std::string, TypeConditions>
        _conditions; ///< Those of the types of the file, by the name in the tree.
    std::map<std::pair<TypeId, Variables>, bool> _canHoldClosable; ///< The answers of canHoldClosable().
    TypeId _unit;
    std::vector<TopLevelInfo> _topLevel;             ///< By the number of the binding.
    Body _body;                                      ///< What the current function has.
    std::vector<LocalId> _placeholders;              ///< What `_` stands for, the innermost last.
    std::vector<ExprId> _main;                       ///< The statements of `main` so far.
    std::vector<typedtree::BindingCleanup> _cleanup; ///< What is closed at the end of `main`.
    std::set<std::string_view> _reported;            ///< What was reported as not supported.
    std::set<LocalId> _newElements;      ///< See ownerOf(): the names of elements that nothing else has.
    std::set<syntax::NodeId> _warned;    ///< What has a warning, since a copy has the same places.
    std::set<syntax::NodeId> _wrongArms; ///< The patterns and bodies of arms that were reported.
    std::size_t _exprCount = 0;          ///< The number of expressions in the tree.
};

} // namespace endo::frontend
