// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <frontend/check/EffectGraph.hpp>
#include <frontend/check/EffectInference.hpp>
#include <frontend/check/EffectShapes.hpp>
#include <frontend/check/HeldTypes.hpp>
#include <frontend/check/Ownership.hpp>
#include <frontend/check/Target.hpp>

/// @file EffectWalk.hpp
/// The walk over a file that finds out its effects.

namespace endo::frontend
{

/// Goes over a file once, in the order of the source, and builds the graph of its effects. A definition at
/// the top level is solved before what follows, and each use of it gets sets of its own.
///
/// Each kind of node has a function here. One without does not compile, so that none is forgotten.
class EffectWalk
{
  public:
    /// @param file The file; must outlive this object, like all others.
    /// @param ownership Who finishes which value in it.
    /// @param endings Which of its functions and loops end.
    /// @param catalogue The built-in functions.
    /// @param imported The modules that it imports.
    /// @param names What the name of an effect that does not exist means.
    EffectWalk(TypedFile const& file,
               Ownership const& ownership,
               Endings const& endings,
               Catalogue const& catalogue,
               ModuleExports const& imported,
               UnknownNames names);

    /// @return The effects.
    [[nodiscard]] EffectsOfFile run() &&;

  private:
    // {{{ What is known

    /// Which arrows the next argument passes.
    enum class Passing : uint8_t
    {
        /// All up to the first result that is no function. The value can be any function, and the first call
        /// may do something already.
        All,
        Next,    ///< Only the next one: the function is known.
        Counted, ///< None that has not been counted.
    };

    /// The value of an expression.
    struct Value
    {
        ShapeId shape { PlainShape };     ///< Its type.
        Passing passing { Passing::All }; ///< What calling it does.
    };

    /// Whether something is a function by its definition.
    enum class DefinitionKind : uint8_t
    {
        Value,    ///< It may be one, but which one is not known.
        Function, ///< It has parameters, or its whole right side is a `fun`.
    };

    /// A ref or variable: an index in `_cells`.
    enum class CellId : std::size_t
    {
    };

    /// A name whose uses share its sets: a local one, or a function in its own group.
    struct SharedName
    {
        ShapeId shape { PlainShape };           ///< Its type.
        std::vector<uint32_t> variables;        ///< The numbers of its type variables.
        DefinitionKind kind {};                 ///< What it is.
        std::optional<uint32_t> fixedArguments; ///< See ResolvedBinding::fixedArguments.
        std::optional<CellId> cell;             ///< The ref that a `let r = ref …` has made.
        std::string name;                       ///< Its name, for messages.
        std::optional<syntax::NodeId> function; ///< A local function, by its pattern.
        std::optional<EffectNode> values;       ///< See Held::values, once something keeps it.
        std::size_t home = 1; ///< How many bodies are around its definition; those further inside hold it.
    };

    /// The parameters of a local function.
    struct LocalFunction
    {
        syntax::NodeId pattern {};       ///< Where it is defined.
        std::vector<ShapeId> parameters; ///< Their types.
    };

    /// A name whose uses each get sets of their own.
    struct KnownName
    {
        EffectType type;                          ///< Its type.
        std::vector<uint32_t> variables;          ///< The numbers of its type variables.
        DefinitionKind kind {};                   ///< What it is.
        std::optional<uint32_t> fixedArguments;   ///< See ResolvedBinding::fixedArguments.
        std::optional<syntax::NodeId> definition; ///< Its NamePattern, if it is in this file.
        std::vector<uint32_t> shown;              ///< See EffectScheme::shown.
        std::vector<uint32_t> kept;               ///< See EffectScheme::kept.
    };

    /// The locals of a function at the top level, or those outside of all functions.
    using Locals = std::unordered_map<typedtree::LocalId, SharedName>;

    /// Whether a definition is at the top level of the file or of an inline module.
    enum class Level : uint8_t
    {
        Local,
        Top,
    };

    /// A type variable with the definition at the top level that numbers it; nothing for all those that share
    /// the numbers of the top-level code.
    using VariableOfOwner = std::pair<std::optional<syntax::NodeId>, uint32_t>;
    using Variables = std::set<VariableOfOwner>;

    /// A ref that a `let r = ref …` makes, or a `let mut` at the top level. Or something whose type has
    /// variables, and that a function keeps: if that leaves the body, they cannot stand for all types.
    struct Cell
    {
        EffectNode uses {};     ///< Is contained in every place that uses it. Has `state` if a ref is shared.
        EffectNode home {};     ///< The body in which it is made.
        uint32_t firstNode = 0; ///< See Home.
        CauseKind kind {};      ///< Ref, Variable or Keeps.
        std::string name;       ///< Its name.
        Level level {};         ///< Where it is defined.
        Variables variables;    ///< Those in the type of something that is kept.
    };

    /// Something that a function keeps, or a `lazy` or `seq`.
    struct Held
    {
        ShapeId shape { PlainShape };          ///< Its type.
        std::optional<CauseKind> ref;          ///< Ref if it is one, Keeps if it can hold one.
        std::optional<typedtree::TypeId> type; ///< Its type in the file.
        /// Goes wherever it is kept, if its type has variables. See Cell.
        std::optional<EffectNode> values;
        std::string name;     ///< Its name, for messages.
        SourceRange range {}; ///< Where it stands.
    };

    /// What stands for a type variable at one use of a definition.
    struct GivenType
    {
        Variables variables; ///< The variables in it, of the definition that uses the other one.
        std::optional<EffectMismatch> mismatch; ///< The mistake if the variable has the limit.
        std::vector<EffectNode> arrows;         ///< Those of functions in it, which then cannot use a ref.
        std::string taker;                      ///< The other definition.
        SourceRange range;                      ///< Where it is used.
    };

    /// The type variables that have a limit which follows from the bodies.
    struct LimitedVariables
    {
        Variables found;                                         ///< The variables.
        std::map<VariableOfOwner, std::vector<GivenType>> given; ///< What stands for all others.
    };

    /// A body that is being looked at, to which the refs in it belong: that of a function, `lazy` or `seq`,
    /// or the code at the top level.
    struct Home
    {
        EffectNode body {};        ///< Its set.
        uint32_t firstNode = 0;    ///< The first set that belongs to something in it.
        std::vector<CellId> cells; ///< What it makes.
        std::vector<Held> held;    ///< What it keeps of the code around it.
    };

    /// How a pattern takes the shape of what it matches.
    enum class Binding : uint8_t
    {
        Direct, ///< A name has the shape itself.
        Copied, ///< A name has a shape of its own, into which more can flow.
    };

    /// A function while its group is being looked at.
    struct Head
    {
        syntax::NodeId pattern {};              ///< Its NamePattern.
        std::string name;                       ///< Its name.
        std::vector<ShapeId> parameters;        ///< The shapes of its parameters.
        ShapeId result { PlainShape };          ///< That of the result.
        bool isResultKnown = false;             ///< Whether `result` is there before the body is looked at.
        EffectNode body { NoEffects };          ///< What its body does.
        EffectNode arrow { NoEffects };         ///< What callers count.
        std::optional<uint32_t> fixedArguments; ///< See ResolvedBinding::fixedArguments.
        std::optional<Locals> locals;           ///< Its own locals, if it is at the top level.
        ShapeId shape { PlainShape };           ///< Its type, once it is finished.
    };

    /// Where a program stands in a command.
    enum class StagePlace : uint8_t
    {
        First, ///< It has the input of the shell, unless a redirect gives it another one.
        Later, ///< It gets the output of what stands in front of it.
    };

    /// What a function or `try` can be left with before its end.
    struct Exit
    {
        std::vector<std::pair<ShapeId, SourceRange>>
            values; ///< Options and results; only their errors count.
    };

    /// A body whose effects are asked for.
    struct Body
    {
        syntax::NodeId pattern {};                ///< Its key in EffectsOfFile::bodies.
        EffectNode node {};                       ///< Its set.
        std::optional<syntax::NodeId> definition; ///< The definition at the top level around it.
        std::optional<syntax::NodeId> owner;      ///< The one that numbers its type variables, see _owner.
    };

    // }}}
    // {{{ Helpers (EffectWalk.cpp)

    [[nodiscard]] std::optional<typedtree::TypeId> typeOf(syntax::NodeId node) const;
    [[nodiscard]] typedtree::Type const* typeAt(syntax::NodeId node) const;
    [[nodiscard]] Target const* targetOf(syntax::NodeId node) const;
    [[nodiscard]] std::vector<uint32_t> variablesOf(syntax::NodeId pattern) const;

    /// Runs a function whose effects go into another set.
    void within(EffectNode body, std::function<void()> const& visit);

    /// What is done here has the effects of a set.
    void count(EffectNode effects, CauseKind kind, std::string name, SourceRange range);

    /// What is done here has some effects.
    void countEffects(typedtree::EffectSet effects,
                      CauseKind kind,
                      std::string name,
                      SourceRange range,
                      EffectCount count = EffectCount::Both);

    /// Something may never end.
    void countEnding(std::unordered_map<syntax::NodeId, EndingOf> const& endings,
                     syntax::NodeId node,
                     CauseKind kind,
                     std::string name);

    /// @return A value of which nothing is known.
    [[nodiscard]] Value unknownValue() { return { .shape = _shapes.unknownShape() }; }

    /// A function of a `let rec` may never end. If nothing is known about that, it may.
    /// @param range Its name.
    void countRecursion(syntax::NodeId function, SourceRange range);

    /// @return The shape of an expression whose value is one of several.
    [[nodiscard]] ShapeId join(syntax::NodeId node, std::span<std::pair<ShapeId, SourceRange> const> values);

    // }}}
    // {{{ Definitions (EffectWalk.cpp)

    void visitAll(std::span<syntax::StmtPtr const> statements, Level level);
    void define(syntax::Pattern const& pattern, SharedName name);
    void bind(syntax::Pattern const& pattern, ShapeId shape, Binding binding = Binding::Direct);
    void bindContent(syntax::Pattern const& pattern, syntax::ConstructorPattern const& node, ShapeId shape);
    void bindAlternatives(syntax::OrPattern const& node, ShapeId shape);
    [[nodiscard]] ShapeId parameterShape(syntax::Parameter const& parameter);
    void swapLocals(Head& head);
    [[nodiscard]] Head headOf(syntax::Binding const& binding, syntax::Let const& let, Level level);
    [[nodiscard]] bool isExported(syntax::Let const& let, Level level) const;
    void visitFunction(syntax::Binding const& binding, Head& head);
    /// Defines a name that is shared by all its uses.
    void share(syntax::Binding const& binding, SharedName name);
    /// Defines a name without parameters for the recursive group in which it is.
    /// @return Its shape there, into which its value has to flow.
    ShapeId shareInGroup(syntax::Binding const& binding);
    /// @param own What shareInGroup() has returned, in a recursive group.
    void visitValue(syntax::Binding const& binding,
                    syntax::Let const& let,
                    Level level,
                    std::optional<ShapeId> own);
    [[nodiscard]] ShapeId functionShape(Head const& head);
    [[nodiscard]] ShapeId resultOf(syntax::Expr const& body,
                                   std::optional<typedtree::TypeId> type,
                                   std::function<Value()> const& visit);
    /// @return What numbers the type variables in a definition at the top level: itself, if it has some.
    [[nodiscard]] std::optional<syntax::NodeId> ownerOf(syntax::Binding const& binding) const;

    /// Forbids the functions that another one takes to use state.
    /// @param taker The one that takes them and runs them on other threads.
    /// @param name Its name.
    void keepStateFrom(ShapeId taker, std::string const& name, SourceRange range);

    /// Adds the level of the lock to a use of a function that takes one, and limits what it runs meanwhile.
    /// @param node The name of the function.
    /// @param value It.
    /// @param name Its name.
    /// @return What it is with these effects.
    [[nodiscard]] Value useLock(syntax::NodeId node,
                                Value const& value,
                                std::string const& name,
                                SourceRange range);

    /// @param limited `_shown` or `_kept`.
    /// @return See EffectScheme::shown and EffectScheme::kept.
    [[nodiscard]] std::vector<uint32_t> limitedOf(syntax::Pattern const& pattern,
                                                  LimitedVariables const& limited) const;
    /// @return A definition at the top level whose shape is finished. The graph has to be solved.
    [[nodiscard]] KnownName knownName(syntax::Pattern const& pattern,
                                      ShapeId shape,
                                      typedtree::TypeId type,
                                      DefinitionKind kind);
    /// Reads off the types of finished definitions at the top level.
    void finish(std::span<std::pair<syntax::Pattern const*, ShapeId> const> names);
    void define(syntax::Let const& let, Level level);

    template <typename Node>
        requires std::same_as<Node, syntax::TypeDecl> || std::same_as<Node, syntax::ImportStmt>
                 || std::same_as<Node, syntax::OpenStmt> || std::same_as<Node, syntax::Break>
                 || std::same_as<Node, syntax::Continue> || std::same_as<Node, syntax::ErrorStmt>
    void visit(syntax::Stmt const& /*statement*/, Node const& /*node*/, Level /*level*/)
    {
    }

    /// Looks at a condition, which must be pure and end.
    void visitCondition(syntax::Expr const& condition);
    /// Looks at the conditions of a function or loop.
    /// @param valueOf Gives the shape of `result` or `self` in a clause, if it is known.
    void visitConditions(syntax::Clauses const& clauses,
                         std::function<std::optional<ShapeId>(syntax::Clause const&)> const& valueOf = {});

    void visit(syntax::Stmt const& statement, syntax::Assert const& node, Level level);
    void visit(syntax::Stmt const& statement, syntax::Assume const& node, Level level);
    void visit(syntax::Stmt const& statement, syntax::ExprStmt const& node, Level level);
    void visit(syntax::Stmt const& statement, syntax::Let const& node, Level level);
    void visit(syntax::Stmt const& statement, syntax::PropertyDecl const& node, Level level);
    void visit(syntax::Stmt const& statement, syntax::ModuleDecl const& node, Level level);
    void visit(syntax::Stmt const& statement, syntax::While const& node, Level level);
    void visit(syntax::Stmt const& statement, syntax::For const& node, Level level);
    void visit(syntax::Stmt const& statement, syntax::Yield const& node, Level level);

    // }}}
    // {{{ Expressions (EffectWalkCall.cpp)

    [[nodiscard]] Value walk(syntax::Expr const& expr);
    void walkIfAny(syntax::ExprPtr const& expr);

    /// @return The shape of the elements of what a `for` or generator runs over. Going through a `seq` may
    /// not end.
    [[nodiscard]] ShapeId elementsOf(syntax::Expr const& source);

    template <typename Node>
        requires std::same_as<Node, syntax::NumberLit> || std::same_as<Node, syntax::StringLit>
                 || std::same_as<Node, syntax::BoolLit> || std::same_as<Node, syntax::UnitLit>
                 || std::same_as<Node, syntax::ValueParameter> || std::same_as<Node, syntax::ErrorExpr>
    [[nodiscard]] Value visit(syntax::Expr const& /*expr*/, Node const& /*node*/)
    {
        return {};
    }

    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::Unreachable const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::Name const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::BuiltinName const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::ValueFulfils const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::Placeholder const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::PlaceholderLambda const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::Paren const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::Tuple const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::List const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::Range const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::Comprehension const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::Record const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::Update const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::Interpolation const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::Unary const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::Binary const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::Call const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::Index const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::Field const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::Lambda const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::If const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::Match const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::TryWith const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::TryFinally const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::Lazy const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::Seq const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::LetIn const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::Block const& node);

    /// Gives a function an argument.
    /// @param argument The shape of the argument, and where it stands.
    /// @param function What is called, for messages.
    [[nodiscard]] Value pass(Value function,
                             std::pair<ShapeId, SourceRange> const& argument,
                             syntax::Expr const& callee);
    [[nodiscard]] std::optional<uint32_t> fixedArgumentsOf(syntax::Expr const& callee);
    [[nodiscard]] static std::string nameOf(syntax::Expr const& callee);

    [[nodiscard]] Value use(syntax::NodeId node, Target const& target, SourceRange range);
    /// @param owner Numbers its type variables.
    [[nodiscard]] Value useShared(syntax::NodeId node,
                                  SharedName const& name,
                                  std::optional<syntax::NodeId> owner,
                                  SourceRange range);
    [[nodiscard]] Value useKnown(syntax::NodeId node,
                                 KnownName const& name,
                                 std::string const& text,
                                 SourceRange range);
    [[nodiscard]] Value useBuiltin(syntax::NodeId node, std::string const& name, SourceRange range);
    /// Counts what something of an earlier part of the session does although it does not declare it: that is
    /// only a warning in a file that the prompt loads. A module with such an error does not run.
    void countUndeclared(ImportRef const& import, SourceRange range);
    [[nodiscard]] Value useImport(syntax::NodeId node, ImportRef const& import, SourceRange range);
    [[nodiscard]] Value useLanguageFunction(syntax::NodeId node, typedtree::EffectSet effects);
    [[nodiscard]] Value useCase(syntax::NodeId node, CaseRef const& target);
    /// Counts that a record is built, if its type is marked with `gc`.
    void countCollected(syntax::Expr const& record);
    [[nodiscard]] Value useConversion(syntax::NodeId node, TypeRef const& type, ShapeKind result);
    [[nodiscard]] KnownName const* importedName(ImportRef const& import);
    [[nodiscard]] ModuleValue const* valueOf(ImportRef const& import) const;
    [[nodiscard]] bool isProperty(ImportRef const& import) const;

    [[nodiscard]] Value member(syntax::Expr const& expr,
                               syntax::Field const& node,
                               std::optional<typedtree::TypeId> type,
                               ShapeId base);
    [[nodiscard]] Value memberFunction(syntax::Expr const& expr, MemberUse const& use, Held const& base);
    [[nodiscard]] Value compose(syntax::Binary const& node);
    [[nodiscard]] Value assign(syntax::Expr const& expr, syntax::Binary const& node);
    void walkFields(std::span<syntax::FieldInit const> fields,
                    std::optional<typedtree::TypeId> type,
                    ShapeId whole);
    /// @param shape The shape of what they get.
    void walkArms(std::span<syntax::Arm const> arms,
                  ShapeId shape,
                  std::vector<std::pair<ShapeId, SourceRange>>& values);

    // }}}
    // {{{ Commands and properties (EffectWalkCommand.cpp)

    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::CommandExpr const& node);
    [[nodiscard]] Value visit(syntax::Expr const& expr, syntax::WordList const& node);
    void walkArgument(syntax::CommandArgument const& argument);

    /// @return What the program itself does.
    typedtree::EffectSet walkProgram(syntax::ProgramStage const& stage, StagePlace place);

    /// Reads a property of this file: calls its `get`.
    /// @param node The name in the expression.
    [[nodiscard]] Value readOwnProperty(syntax::NodeId node, typedtree::BindingId binding, SourceRange range);
    /// Sets a property of this file: gives the value to its `set`.
    /// @param value The shape of the value, and where it stands.
    /// @param property The name in front of the `<-`.
    void writeOwnProperty(typedtree::BindingId binding,
                          std::pair<ShapeId, SourceRange> const& value,
                          syntax::Expr const& property);
    [[nodiscard]] Value readShellProperty(syntax::NodeId node, std::string name, SourceRange range);
    void writeShellProperty(std::string const& name, ShapeId value, SourceRange range);
    [[nodiscard]] Value readImportedProperty(syntax::NodeId node, ImportRef const& import, SourceRange range);
    void writeImportedProperty(ImportRef const& import, ShapeId value, SourceRange range);
    /// Reads a property of which nothing is known, nor what a function in it does.
    [[nodiscard]] Value readUnknownProperty(syntax::NodeId node, std::string name, SourceRange range);
    /// Sets a property whose code is not in this file.
    /// @param effects What its `set` does, without the functions in the value.
    void writeForeignProperty(std::string const& name,
                              typedtree::EffectSet effects,
                              ShapeId value,
                              SourceRange range);

    /// @param function The name of what finishes a value, as in `closed by File.close`.
    /// @return What that does.
    /// Counts what the function does that finishes a value.
    /// @param kind The kind of the value; null if it is not known.
    /// @param name The name of the value.
    /// @param range Where that is.
    void countFinishing(OwnedKind const* kind, std::string name, SourceRange range);
    /// @return What finishes the value of the name of a `let use`; empty if that is not known.
    [[nodiscard]] OwnedKind const* finisherOf(syntax::NodeId pattern);
    /// `let use`: something is finished when the block ends.
    void finishLater(syntax::Pattern const& pattern);
    /// Counts what ends each name of a pattern that ends without a word.
    void finishNames(syntax::Pattern const& pattern);
    /// Parameters with `own`: what the function still has is finished when it ends.
    void finishParameters(std::span<syntax::Parameter const> parameters);
    /// The end of an arm, or of a round of a `for`, finishes some values.
    /// @param pattern The pattern that names them.
    void finishValues(syntax::Pattern const& pattern, std::span<FinishedValue const> values);
    /// `let export`, or an assignment to such a variable: the value is also an environment variable, which
    /// all parts of the program share.
    void exportVariable(std::string name, SourceRange range);

    // }}}
    // {{{ State (EffectWalkState.cpp)

    /// Looks at a body to which refs can belong.
    /// @param visit Looks at it and returns the shape of its result.
    void inBody(EffectNode body, std::function<ShapeId()> const& visit);

    CellId addCell(CauseKind kind, std::string name, Level level);

    [[nodiscard]] Cell const& cellAt(CellId cell) const { return _cells[std::to_underlying(cell)]; }

    /// @return What stands behind the `ref`, if an expression is a call of it.
    [[nodiscard]] syntax::Expr const* contentOfNewRef(syntax::Expr const& expr) const;
    /// @return The shape and the ref of `let r = ref …`; nothing for any other definition.
    [[nodiscard]] std::optional<std::pair<ShapeId, CellId>> newRef(syntax::Binding const& binding,
                                                                   syntax::Let const& let,
                                                                   Level level);
    /// A `let mut` at the top level.
    void defineVariable(typedtree::BindingId binding, syntax::Pattern const& pattern);

    [[nodiscard]] std::optional<CellId> cellOf(Target const& target) const;
    void useCell(CellId cell, std::string name, SourceRange range);
    /// `r.value`, or `r <- …`.
    void useRef(syntax::Expr const& ref);

    /// @return Whether a value of a type can hold a ref, whose content its text shows. One that is too large
    /// to
    ///         look through can.
    [[nodiscard]] bool holdsRef(typedtree::TypeId type) { return _refHolders.canHold(type); }

    void useVariable(std::string name, SourceRange range, typedtree::BindingId binding);
    /// Each body between a name and its definition keeps it.
    /// @param value What the name stands for.
    void hold(syntax::NodeId node, Target const& target, Value value, SourceRange range);
    /// A set gets the effects of what it keeps.
    void keep(EffectNode keeper, Held const& held);
    /// @return An argument, as something that a function keeps.
    [[nodiscard]] Held heldArgument(syntax::Expr const& argument, ShapeId shape);
    /// @return See Held::ref.
    [[nodiscard]] std::optional<CauseKind> refIn(std::optional<typedtree::TypeId> type);
    /// @return What a call gives. If that is a function, it can keep the arguments.
    [[nodiscard]] Value withKept(Value result, std::span<Held const> arguments);
    /// A name is used. If it is that of a ref, and not in one of the two places of useRef(), others can have
    /// the ref from now on.
    void mention(syntax::NodeId node, Target const& target);
    [[nodiscard]] bool isVariable(Target const& target) const;

    /// @param type The type of something that is kept.
    /// @param home The number of bodies around its definition.
    /// @return See Held::values.
    [[nodiscard]] std::optional<EffectNode> valuesOf(std::optional<typedtree::TypeId> type, std::size_t home);

    /// Every use of a ref or variable has the effect `state`. The variables in the type of something that is
    /// kept cannot stand for all types.
    void share(CellId cell);
    /// Follows a ref to all places that use it, and notes each `lazy` and `seq` among them.
    /// @param outside Sets that are not inside of its home.
    /// @return Whether one of the places is not inside.
    [[nodiscard]] bool leavesHome(CellId cell, std::unordered_set<EffectNode> const& outside);
    [[nodiscard]] std::unordered_set<EffectNode> arrowsIn(ShapeId shape) const;
    /// A body is finished: shares what leaves it.
    /// @param result The shape of its result.
    void settle(ShapeId result);
    /// Shares the refs of the top-level code that are in functions at the top level.
    /// @param names The definitions that are to be finished.
    void shareUsedIn(std::span<std::pair<syntax::Pattern const*, ShapeId> const> names);

    // }}}
    // {{{ Texts (EffectWalkText.cpp)

    /// @return The type variables whose values the text of a value shows.
    [[nodiscard]] Variables shownIn(typedtree::TypeId type) const;
    /// @return The type variables of whose values a value has some, now or later.
    [[nodiscard]] Variables keptIn(typedtree::TypeId type) const;
    /// Some type variables have a limit, and so has all that was given for them.
    void limit(LimitedVariables& limited, Variables const& variables);
    /// Something is given for a type variable that has a limit.
    void check(GivenType const& given);
    /// Something is given for a type variable that maybe later gets a limit.
    static bool isFree(GivenType const& given);
    void giveFor(LimitedVariables& limited, VariableOfOwner const& variable, GivenType given);
    /// @param node The use of the other definition.
    /// @param name Its name.
    [[nodiscard]] GivenType givenType(syntax::NodeId node,
                                      typedtree::TypeId type,
                                      std::string const& name,
                                      SourceRange range);
    /// The same if the other definition keeps the value.
    /// @param shape The type.
    [[nodiscard]] GivenType givenToKeep(syntax::NodeId node,
                                        typedtree::TypeId type,
                                        ShapeId shape,
                                        std::string const& name,
                                        SourceRange range);
    /// A text is made of a value whose type is known here, maybe but for some variables.
    void showText(typedtree::TypeId type, syntax::Expr const& value);
    /// Notes which argument of a call holds a ref, for messages.
    void noteRefArgument(syntax::Expr const& call);

    // }}}
    // {{{ Results (EffectWalk.cpp)

    [[nodiscard]] BodyEffects effectsOf(Body const& body, std::span<EffectEdgeId const> edges) const;
    /// Nobody says which functions a local function gets that no code calls which can run.
    void openUncalled();
    /// @return Whether the effect that an edge brings into a body has come out of that body before.
    /// @return Why a body itself may not end: the first loop or recursion that is not one of another
    ///         definition; nothing if there is none.
    /// @param edges The edges to the body.
    [[nodiscard]] std::optional<EffectCause> ownRepetition(EffectNode body,
                                                           std::span<EffectEdgeId const> edges) const;
    /// @return Whether a function that is built in takes a `seq`. Those end as soon as it does.
    [[nodiscard]] bool takesSequence(std::string const& name) const;
    [[nodiscard]] bool comesFrom(EffectNode body, EffectEdgeId edge, typedtree::Effect effect) const;
    [[nodiscard]] EffectCause causeOf(EffectEdgeId edge, typedtree::Effect effect) const;
    [[nodiscard]] std::vector<EffectMismatch> mismatches() const;
    [[nodiscard]] std::string helperBehind(EffectEdgeId edge,
                                           typedtree::Effect effect,
                                           SourceRange const& inside) const;

    // }}}

    TypedFile const& _file;
    Ownership const& _ownership;
    UnknownNames _unknownNames;
    Endings const& _endings;
    Catalogue const& _catalogue;
    EffectGraph _graph;
    EffectShapes _shapes;
    std::map<std::string_view, ModuleInterface const*> _modules; ///< The imported ones, by their own names.
    std::set<TypeName> _collected;                               ///< The types that are marked with `gc`.

    EffectNode _here { NoEffects }; ///< What the code that is being looked at does.
    Locals _locals;
    std::vector<std::optional<KnownName>> _topLevel;             ///< By BindingId.
    std::unordered_map<typedtree::BindingId, SharedName> _group; ///< The functions of the group at hand.
    std::vector<Cell> _cells;
    std::size_t _bodiesAhead = 0;      ///< 1 while the parameters of a body are defined, before it begins.
    EffectNode _refHeld { NoEffects }; ///< Has the effect `state`: what holds a ref has it from here.
    std::unordered_map<typedtree::BindingId, CellId> _topLevelCells;
    HeldTypes _refHolders; ///< Tells which types hold a ref.
    std::optional<syntax::NodeId>
        _owner;              ///< The definition at the top level that numbers the type variables.
    LimitedVariables _shown; ///< Those of whose values a text is made.
    LimitedVariables _kept;  ///< Those whose values are kept, see EffectScheme::kept.
    std::vector<EffectMismatch> _textMismatches;
    std::unordered_map<syntax::NodeId, syntax::Expr const*>
        _refArguments;                                        ///< By the function that gets them.
    std::unordered_map<syntax::NodeId, uint32_t> _lockLevels; ///< See lockLevelsIn().
    std::vector<Home> _homes;                  ///< The bodies around the code, with that of the file first.
    std::set<CellId> _usedCells;               ///< Those of the file used since the last finish().
    std::optional<syntax::NodeId> _refInPlace; ///< The name in the `r.value` or `r <- …` at hand.
    std::unordered_map<EffectEdgeId, std::string> _refsInBodies; ///< The refs used in a `lazy` or `seq`.
    std::map<std::string, KnownName, std::less<>> _builtins;
    std::map<ImportRef, std::optional<KnownName>> _imports;
    std::vector<LocalFunction> _localFunctions;   ///< All of them.
    std::vector<syntax::NodeId> _functionsAround; ///< The local functions around the code.
    /// Which local functions are used by the code of a local one, or by all other code.
    std::map<std::optional<syntax::NodeId>, std::set<syntax::NodeId>> _usedBy;
    std::vector<ShapeId> _placeholders; ///< The parameters of the functions with `_` around the code.
    std::vector<Exit> _exits;           ///< The functions and `try` around the code.
    std::vector<ShapeId> _sequences;    ///< The elements of the `seq` around the code.
    std::map<std::string_view, ShapeId> const* _alternatives = nullptr; ///< The names of an OrPattern.
    std::optional<syntax::NodeId> _definition; ///< The definition at the top level around the code.
    std::optional<std::pair<syntax::NodeId, std::string>> _lambdaName; ///< The name of the next lambda.
    std::vector<std::pair<syntax::Pattern const*, ShapeId>> _names;    ///< Names at the top level to finish.

    std::unordered_map<syntax::NodeId, std::string>
        _recursive; ///< The functions of each `let rec` so far, and their names.

    std::optional<ShapeId> _clauseValue; ///< What `result` or `self` is in the clause at hand.
    std::vector<Body> _bodies;
    std::unordered_map<EffectNode, syntax::NodeId> _sharedArrows; ///< The definitions with these sets.
    std::unordered_map<EffectNode, std::string>
        _helperParameters; ///< Arrows in parameters of local functions.
    EffectsOfFile _result;
};

} // namespace endo::frontend
