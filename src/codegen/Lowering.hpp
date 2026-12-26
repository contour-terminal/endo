// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/CompiledModule.hpp>
#include <codegen/Countdown.hpp>
#include <codegen/Exits.hpp>
#include <codegen/FunctionBuilder.hpp>
#include <codegen/FunctionValues.hpp>
#include <codegen/LastUses.hpp>
#include <codegen/ModuleBuilder.hpp>
#include <codegen/Objects.hpp>
#include <codegen/Representation.hpp>
#include <codegen/RuntimeTypes.hpp>
#include <typedtree/Tree.hpp>

/// @file Lowering.hpp
/// What the lowering of all kinds of nodes shares.
///
/// To add a kind of node, write a function `Lowered lowerX(Lowering&, typedtree::Expr const&, XExpr const&)`
/// in the Lowering*.cpp of its group and a row `rule<XExpr, lowerX>()` in the table at the end of that file.
/// A new file also needs its table declared below and listed in Lowering.cpp.
///
/// To compile a built-in in place, give it the home InPlace in Builtins.cpp, write a LowerFunction for its
/// call and add a BuiltinRule to the table of the group, such as numberBuiltins().
///
/// Code that calls, throws or returns goes through Lowering::call() and Lowering::fail(), or through
/// Lowering::countdown() where neither fits: a loop around it may hold the countdown to the next question for
/// Ctrl-C in a local.

namespace endo::codegen
{

/// The outcome of writing code: nothing, or why the tree cannot be compiled.
using Lowered = std::expected<void, CompileError>;

/// @param kind What a node is.
/// @return What the instructions of such a node do for its place, without those of its children.
[[nodiscard]] InstructionRole roleOf(typedtree::ExprKind const& kind) noexcept;

/// The error for a part of the tree that a later version of the compiler will accept.
/// @param what The part.
/// @param range Its place; without one, that of the expression being lowered is used.
/// @return The error.
[[nodiscard]] std::unexpected<CompileError> notSupported(
    std::string_view what, std::optional<typedtree::SourceRange> range = std::nullopt);

/// Refuses a function or file if checks of clauses are missing from the tree.
/// @param clauses The clauses.
/// @param range The place of the function; nothing for the file.
/// @return Nothing, or the error.
[[nodiscard]] Lowered requireChecked(std::span<typedtree::ClauseKind const> clauses,
                                     std::optional<typedtree::SourceRange> range);

/// Pushes the value that a WebAssembly local of a type starts with.
/// @param code The code under construction.
/// @param type The type; no reference that cannot be null.
void pushDefault(ExpressionBuilder& code, wasm::ValueType const& type);

class ModuleContext;

/// Where the values are that code works with.
enum class ValueMode : uint8_t
{
    Collected, ///< In the memory that WebAssembly collects.
    Counted,   ///< In linear memory, with a count of their users.
    Island,    ///< Collected for a moment, in a module with counted values; see Crossing.hpp.
};

/// A function of a module that makes the description of a type; see TypeDescriptions.hpp.
struct DescriptionMaker
{
    /// Whether its code is there.
    enum class State : uint8_t
    {
        Started,
        Complete,
    };

    FunctionRef function {};      ///< The function.
    State state = State::Started; ///< How far it is.
};

/// Those of a module, by what they describe.
using DescriptionMakers = std::map<std::string, DescriptionMaker>;

/// A function that generated code can call directly.
struct CallTarget
{
    FunctionRef function {};                ///< The function.
    std::vector<Representation> parameters; ///< What it takes. Those of layout Nothing are not passed.
    Representation result;                  ///< What it returns.
    /// How many descriptions of types it takes behind its parameters, if values are counted: one for each of
    /// its generics.
    std::size_t descriptions = 0;
};

/// The WebAssembly type of a function.
/// @param parameters What it takes.
/// @param result What it returns.
/// @return The type.
[[nodiscard]] wasm::FuncType signatureOf(std::span<Representation const> parameters,
                                         Representation const& result);

/// The same for a function whose types are known, with the descriptions that it takes.
/// @param target The function.
[[nodiscard]] wasm::FuncType signatureOf(CallTarget const& target);

/// How a function that another module or the runtime module implements is called.
/// @param module The module under construction.
/// @param used The function, as the tree lists it.
/// @return What it takes and returns, still without the function; or the error that a type is not supported
///         yet.
[[nodiscard]] std::expected<CallTarget, CompileError> signatureOf(ModuleContext& module,
                                                                  typedtree::UsedFunction const& used);

class LocalStorage;

/// The module under construction, with what all its functions share.
class ModuleContext
{
  public:
    /// Starts a module. All arguments have to outlive this object.
    /// @param tree The tree being compiled.
    /// @param proofs Which of its marks are proven.
    /// @param runtime The types of the runtime module.
    /// @param builder The module.
    /// @param lastUses Where all functions are done with their values, if those are counted. Without it, they
    /// are collected.
    /// @param sharing Whether threads share the memory of counted values.
    ModuleContext(typedtree::Tree const& tree,
                  typedtree::ProofTable const& proofs,
                  RuntimeTypes const& runtime,
                  ModuleBuilder& builder,
                  std::optional<LastUses> lastUses = std::nullopt,
                  wasm::Sharing sharing = wasm::Sharing::Shared) noexcept;

    /// @return The tree being compiled.
    [[nodiscard]] typedtree::Tree const& tree() const noexcept { return _tree; }

    /// @return The module.
    [[nodiscard]] ModuleBuilder& builder() noexcept { return _builder; }

    /// @return Whether values are counted, and not collected.
    [[nodiscard]] bool isCounted() const noexcept { return _mode == ValueMode::Counted; }

    /// @return How code is written now.
    [[nodiscard]] ValueMode mode() const noexcept { return _mode; }

    /// Changes how code is written from now on. A module starts as Counted if it was given last uses.
    /// @return How it was before.
    [[nodiscard]] ValueMode setMode(ValueMode mode) noexcept { return std::exchange(_mode, mode); }

    /// @return The functions that copy between counted and collected values, by what they copy; see
    /// Crossing.cpp.
    [[nodiscard]] std::map<std::string, FunctionRef>& copiers() noexcept { return _copiers; }

    /// @return Where the functions of a module with counted values are done with them.
    [[nodiscard]] LastUses const& lastUses() const { return _lastUses.value(); }

    /// @return Whether a `break`, `continue` or early exit can leave the value of an operand behind.
    [[nodiscard]] bool canBeLeftBehind(typedtree::ExprId id) const { return _leftBehind.contains(id); }

    /// Imports the memory in which counted values are.
    void useHeap();

    /// Imports a function of the module for counted values, counted.wat.
    /// @param name What it is exported as.
    /// @param type Its type.
    [[nodiscard]] FunctionRef countedFunction(std::string_view name, wasm::FuncType const& type);

    /// Finds the global that keeps a literal as a counted text once it was made, for all equal literals. It
    /// starts as 0.
    /// @param text The literal.
    [[nodiscard]] GlobalRef countedLiteral(std::string const& text);

    /// Finds the global for the description of a type without variables; see TypeDescriptions.hpp. It starts
    /// as 0.
    /// @param type The type.
    [[nodiscard]] GlobalRef descriptionGlobal(typedtree::TypeId type);

    /// Finds the global for something about the code of a function value, such as its number. It starts as 0.
    /// @param what What it holds.
    /// @param code The code.
    [[nodiscard]] GlobalRef functionGlobal(std::string_view what, FunctionRef code);

    /// @return The functions that make descriptions, by what they describe; see TypeDescriptions.hpp.
    [[nodiscard]] DescriptionMakers& descriptionMakers() noexcept { return _descriptionMakers; }

    /// @param mark A mark of the tree.
    /// @return Whether its check can be left out.
    [[nodiscard]] bool isProven(typedtree::MarkId mark) const;

    /// @param name The name of a type in runtime.wat, without `$`.
    /// @return The type, declared in this module.
    [[nodiscard]] TypeRef runtimeType(std::string_view name);

    /// @param name What runtime.wat exports a function as.
    /// @return The function, imported.
    [[nodiscard]] FunctionRef runtimeFunction(std::string_view name);

    /// Finds a type of the module for threads and locks, threads.wat.
    /// @param name Its name there, without `$`.
    [[nodiscard]] TypeRef threadsType(std::string_view name);

    /// Imports a function of that module, which a session only loads for modules that do so.
    /// @param name What it is exported as.
    [[nodiscard]] FunctionRef threadsFunction(std::string_view name);

    /// Imports a function of the module for buffers, buffers.wat.
    /// @param name What it is exported as.
    [[nodiscard]] FunctionRef buffersFunction(std::string_view name);

    /// @param name What runtime.wat exports a global as.
    /// @return The global, imported.
    [[nodiscard]] GlobalRef runtimeGlobal(std::string_view name);

    /// @param name What runtime.wat exports an exception tag as.
    /// @return The tag, imported.
    [[nodiscard]] TagRef runtimeTag(std::string_view name);

    /// @param name The name of a host function.
    /// @param type Its type.
    /// @return The function, imported.
    [[nodiscard]] FunctionRef hostFunction(std::string_view name, wasm::FuncType const& type);

    /// @return The number of this module in its session, a constant global.
    [[nodiscard]] GlobalRef moduleNumber();

    /// Adds what is constant in a `command`.
    /// @param command The description.
    /// @return Its number, which the runtime module's `run_command` takes.
    [[nodiscard]] uint32_t addCommand(CommandDescription command);

    /// Hands out the descriptions added so far.
    /// @return Them, by number.
    [[nodiscard]] std::vector<CommandDescription> takeCommands() noexcept { return std::move(_commands); }

    /// Adds a table that the module shows.
    /// @param table What is constant in it.
    /// @return Its number.
    [[nodiscard]] uint32_t addTable(TableDescription table);

    /// @return The tables added, by number. They are gone afterwards.
    [[nodiscard]] std::vector<TableDescription> takeTables() noexcept { return std::move(_tables); }

    /// @param key A name for it in the module.
    /// @param initial Writes its value, the first time.
    /// @return A constant global that is made once.
    [[nodiscard]] GlobalRef sharedGlobal(std::string const& key,
                                         wasm::GlobalType const& type,
                                         std::function<void(ExpressionBuilder&)> const& initial);

    /// @return The number of a function that goes to other threads: 0 for the first one of the module.
    [[nodiscard]] uint32_t addThreadPlace() noexcept { return _threadPlaces++; }

    /// @return How many of them there are.
    [[nodiscard]] uint32_t threadPlaces() const noexcept { return _threadPlaces; }

    /// Makes a top-level function known, so that it can be called.
    /// @param binding The function in the tree.
    /// @param target The function in the module.
    void declare(typedtree::BindingId binding, CallTarget target);

    /// @param binding A top-level function given to declare().
    /// @return The function in the module.
    [[nodiscard]] CallTarget const& function(typedtree::BindingId binding) const;

    /// Adds the global of a top-level value, which starts as zero or null. The validator makes sure that
    /// nobody reads it before its `initTopLevel` has run.
    /// @param binding The value in the tree.
    /// @param representation How it looks.
    void declareValue(typedtree::BindingId binding, Representation const& representation);

    /// @param binding A top-level value given to declareValue().
    /// @return Where it lives.
    [[nodiscard]] LocalStorage const& value(typedtree::BindingId binding) const;

    /// Finds the bytes of a string literal, which equal literals share.
    /// @param text The literal.
    /// @return The data segment that holds it and nothing else.
    [[nodiscard]] DataRef literalData(std::string const& text);

    /// Finds the global that keeps the object of a literal once it was made, for all equal literals. It
    /// starts as null.
    /// @param typeName The type of the object in runtime.wat, without `$`.
    /// @param text The literal.
    /// @return The global, which accepts null.
    [[nodiscard]] GlobalRef literalGlobal(std::string_view typeName, std::string const& text);

    /// @return The descriptors of the module.
    [[nodiscard]] Objects& objects() noexcept { return _objects; }

    /// @return The function values of the module that capture nothing.
    [[nodiscard]] FunctionValues& functionValues() noexcept { return _functionValues; }

    /// Says whose code is written from now on, with the lambdas inside.
    /// @param function A top-level function; nothing for the top-level statements.
    void startOwner(std::optional<typedtree::BindingId> function) noexcept { _owner = function; }

    /// Where a local of the source lives in one function of the module.
    struct BoundLocal
    {
        std::optional<typedtree::BindingId> owner; ///< See startOwner(); with it, the number is unique.
        typedtree::LocalId local {};               ///< The local.
        FunctionRef function {};                   ///< The function of the module.
        VariablePlace place;                       ///< Where it lives there.
        std::string_view runtimeType;              ///< As in Representation.
        std::vector<uint32_t> descriptions;        ///< See DebugVariable::descriptions.
    };

    /// Notes where a local lives, for a debugger.
    /// @param local The local.
    /// @param code The function of the module.
    /// @param storage Where it lives.
    /// @param descriptions Where the function has the descriptions of its type variables.
    void noteLocal(typedtree::LocalId local,
                   FunctionBuilder const& code,
                   LocalStorage const& storage,
                   std::span<Local const> descriptions);

    /// @return What noteLocal() was told, in that order.
    [[nodiscard]] std::span<BoundLocal const> boundLocals() const noexcept { return _boundLocals; }

  private:
    /// The references looked up so far, by name.
    template <typename Reference>
    using Known = std::map<std::string, Reference, std::less<>>;

    /// Finds the global with a key, an `i32` that starts as 0.
    [[nodiscard]] GlobalRef zeroGlobal(std::string const& key);

    typedtree::Tree const& _tree;
    typedtree::ProofTable const& _proofs;
    RuntimeTypes const& _runtime;
    ModuleBuilder& _builder;
    Known<TypeRef> _types;
    Known<FunctionRef> _functions;
    Known<GlobalRef> _globals;
    Known<TagRef> _tags;
    std::map<typedtree::BindingId, CallTarget> _declared;
    std::map<typedtree::BindingId, LocalStorage> _values;
    Known<DataRef> _literalData;
    Known<GlobalRef> _literalGlobals;
    std::vector<CommandDescription> _commands;
    std::vector<TableDescription> _tables; ///< By their numbers.
    uint32_t _threadPlaces = 0;            ///< How many functions go to other threads.
    Objects _objects;
    FunctionValues _functionValues;
    std::optional<typedtree::BindingId> _owner;  ///< See startOwner().
    std::optional<LastUses> _lastUses;           ///< See isCounted().
    wasm::Sharing _sharing;                      ///< See the constructor.
    std::set<typedtree::ExprId> _leftBehind;     ///< See canBeLeftBehind().
    ValueMode _mode;                             ///< See mode().
    std::map<std::string, FunctionRef> _copiers; ///< See copiers().
    DescriptionMakers _descriptionMakers;        ///< See descriptionMakers().
    std::vector<BoundLocal> _boundLocals;
};

/// Where a local or a top-level value of the source lives. All lowering reads and writes through this, so
/// that the same code works in a function, in the body of a sequence and at the top level.
class LocalStorage
{
  public:
    /// A field of an object that outlives the call.
    struct FrameSlot
    {
        Local frame;    ///< Holds the object.
        TypeRef type;   ///< The type of the object.
        uint32_t field; ///< The field.
    };

    /// A WebAssembly local, a field of a frame or a global. A value of layout Nothing is nowhere.
    using Place = std::variant<std::monostate, Local, FrameSlot, GlobalRef>;

    /// Describes a place, which has to exist: a local of type `representation.value`, or a field or global of
    /// type slotType().
    /// @param place The place; std::monostate exactly if @p representation has the layout Nothing.
    /// @param representation How the values look.
    LocalStorage(Place place, Representation const& representation);

    /// The type that a frame or global needs to hold values, whose type may have no default value: it accepts
    /// null then, which stands there until the first write().
    /// @param representation How the values look; not of layout Nothing.
    /// @return The type.
    [[nodiscard]] static wasm::ValueType slotType(Representation const& representation) noexcept;

    /// How the values look.
    /// @return The representation.
    [[nodiscard]] Representation const& representation() const noexcept { return _representation; }

    /// Where it lives, as a debugger sees it.
    /// @param code The function that uses it.
    /// @return The place; std::monostate also for a global, which no local lives in.
    [[nodiscard]] VariablePlace placeIn(FunctionBuilder const& code) const;

    /// The global it lives in.
    /// @return The global; nothing if it lives elsewhere or nowhere.
    [[nodiscard]] std::optional<GlobalRef> global() const noexcept;

    /// @return The WebAssembly local, if it lives in one.
    [[nodiscard]] std::optional<Local> local() const noexcept;

    /// Pushes the value.
    /// @param code The function under construction.
    void read(FunctionBuilder& code) const;

    /// Pushes whether a global was written yet, as an `i32`.
    /// @param code The function under construction.
    void readIsSet(FunctionBuilder& code) const;

    /// Sets the value.
    /// @param code The function under construction.
    /// @param pushValue Pushes the new value. It is called exactly once.
    /// @return What @p pushValue returned.
    [[nodiscard]] Lowered write(FunctionBuilder& code, std::function<Lowered()> const& pushValue) const;

  private:
    Place _place;
    Representation _representation;
};

/// Where `break` and `continue` go.
struct LoopLabels
{
    Label end;  ///< Behind the loop.
    Label next; ///< Where the next iteration starts.
};

/// The same, with the cleanup on the way.
struct LoopTargets
{
    JumpTarget end;  ///< Behind the loop.
    JumpTarget next; ///< Where the next iteration starts.
};

class SequenceCode;
struct FunctionsForRuntime;

/// What the body of a function is in the source.
enum class BodyKind : uint8_t
{
    Function, ///< The body of a function or a lambda, or code that the compiler invented.
    Main,     ///< The top-level statements.
};

/// Compiles the body of one function. A lowered expression leaves its value on the operand stack, in the
/// representation of its type.
class Lowering
{
  public:
    /// Starts a body. The first two arguments have to outlive this object.
    /// @param module The module under construction.
    /// @param code The function under construction.
    /// @param result What the function returns.
    /// @param kind What the body is.
    Lowering(ModuleContext& module,
             FunctionBuilder& code,
             Representation const& result,
             BodyKind kind = BodyKind::Function) noexcept;

    /// @return The module under construction.
    [[nodiscard]] ModuleContext& module() noexcept { return _module; }

    /// @return The function under construction.
    [[nodiscard]] FunctionBuilder& code() noexcept { return _code; }

    /// @return What the function returns.
    [[nodiscard]] Representation const& result() const noexcept { return _result; }

    /// @return What the body is.
    [[nodiscard]] BodyKind kind() const noexcept { return _kind; }

    /// @param id An expression of the tree, or one made by invent().
    /// @return The expression. Valid as long as this object.
    [[nodiscard]] typedtree::Expr const& expr(typedtree::ExprId id) const;

    /// Makes an expression that the tree does not have, to write its code with the rules for those it has.
    /// @param expr The expression. The validator does not see it, so it has to obey all rules.
    /// @return Its id, which only this object knows.
    [[nodiscard]] typedtree::ExprId invent(typedtree::Expr expr);

    /// Writes the code of an expression.
    /// @param id The expression.
    /// @return Nothing, or why it cannot be compiled.
    [[nodiscard]] Lowered lower(typedtree::ExprId id);

    /// @return The expression that a rule is called for. Another one as soon as the rule lowers a child.
    [[nodiscard]] typedtree::ExprId current() const noexcept { return _current; }

    /// @return Where the functions of the module are done with counted values.
    [[nodiscard]] LastUses const& lastUses() const { return _module.lastUses(); }

    /// Says where the function has the descriptions of its type variables. Without a call, it has none.
    /// @param descriptions One for each variable, in order.
    void setDescriptions(std::vector<Local> descriptions) { _descriptions = std::move(descriptions); }

    /// @return Where the descriptions of its type variables are.
    [[nodiscard]] std::span<Local const> descriptions() const noexcept { return _descriptions; }

    /// Notes what a way out releases behind a `finally` part that it passes.
    /// @param part The `tryFinally`.
    /// @param target The number of the target of the way out. All that go there release the same.
    /// @param locals What it releases.
    void noteBehind(typedtree::ExprId part, uint32_t target, Locals const& locals)
    {
        _behind.insert_or_assign(std::pair { part, target }, locals);
    }

    /// @return What noteBehind() was told; null if nothing.
    [[nodiscard]] Locals const* behind(typedtree::ExprId part, uint32_t target) const
    {
        auto const found = _behind.find(std::pair { part, target });
        return found != _behind.end() ? &found->second : nullptr;
    }

    /// Keeps the value on the stack in a local, too, if a way out could leave it behind while it waits for
    /// the rest of the expression that it is an operand of.
    /// @param id The operand.
    /// @param representation How its value looks.
    void hold(typedtree::ExprId id, Representation const& representation);

    /// Says that somebody has already done with an operand what holding it would be for.
    void letGo(typedtree::ExprId id) { _held.erase(id); }

    /// @return Where hold() has put an operand; null if there is nothing to release.
    [[nodiscard]] std::pair<Representation, Temporary> const* held(typedtree::ExprId id) const
    {
        auto const found = _held.find(id);
        return found != _held.end() ? &found->second : nullptr;
    }

    /// Says that the function goes through a sequence with counted values; see CountedSequences.hpp.
    /// @param sequence What knows how it stops and goes on. Has to outlive this object.
    void setSequence(SequenceCode* sequence) noexcept { _sequence = sequence; }

    /// @return What setSequence() was told; null for any other function.
    [[nodiscard]] SequenceCode* sequence() const noexcept { return _sequence; }

    /// Says what becomes of function values that the call under construction hands to the runtime.
    /// @param functions Where they are noted; null if it cannot get any. Has to outlive the call.
    /// @return What was set before.
    FunctionsForRuntime* setFunctionsForRuntime(FunctionsForRuntime* functions) noexcept
    {
        return std::exchange(_functionsForRuntime, functions);
    }

    /// @return What setFunctionsForRuntime() was told.
    [[nodiscard]] FunctionsForRuntime* functionsForRuntime() const noexcept { return _functionsForRuntime; }

    /// Says that the next path has nothing to release for some locals, since they never got their values.
    /// @param locals The locals.
    void passAtStart(Locals locals) { _passed = std::move(locals); }

    /// @return What passAtStart() was told since the last call.
    [[nodiscard]] Locals takePassed() { return std::exchange(_passed, {}); }

    /// Writes the code of an expression that need not be one of the tree.
    /// @param node The expression.
    /// @return Nothing, or why it cannot be compiled.
    [[nodiscard]] Lowered lower(typedtree::Expr const& node);

    /// Writes the code of several expressions, in their order.
    /// @param ids The expressions.
    /// @return Nothing, or why one cannot be compiled.
    [[nodiscard]] Lowered lowerAll(std::span<typedtree::ExprId const> ids);

    /// Writes the code of an expression and brings its value into the representation needed.
    /// @param id The expression.
    /// @param wanted The representation.
    /// @return Nothing, or why it cannot be compiled.
    [[nodiscard]] Lowered lowerAs(typedtree::ExprId id, Representation const& wanted);

    /// Makes a local known.
    /// @param local The local.
    /// @param storage Where it lives.
    void bind(typedtree::LocalId local, LocalStorage const& storage);

    /// Adds a local of the source to the function and makes it known. One that bind() has given a place, such
    /// as in the frame of a sequence, keeps it.
    /// @param local The local.
    /// @param name Its name; empty for one that the checker invented.
    /// @param representation How its values look.
    /// @return Where it lives. It has to be written before it is read.
    LocalStorage const& declareLocal(typedtree::LocalId local,
                                     std::string_view name,
                                     Representation const& representation);

    /// @param local A local given to bind().
    /// @return Where it lives.
    [[nodiscard]] LocalStorage const& storageOf(typedtree::LocalId local) const;

    /// The countdown to the next question for Ctrl-C. Everything that calls or leaves goes through it.
    /// @return It.
    [[nodiscard]] Countdown& countdown() noexcept { return _countdown; }

    /// The ways out of scopes and of the function.
    /// @return Them.
    [[nodiscard]] Exits& exits() noexcept { return _exits; }

    /// Writes a call of a function whose arguments are on the stack.
    /// @param function The function.
    /// @param position Whether its result is to be returned at once.
    void call(FunctionRef function, typedtree::CallPosition position = typedtree::CallPosition::Inner);

    /// Writes the body of a loop, in which `break` and `continue` refer to that loop.
    /// @param labels Where they go.
    /// @param body The body.
    /// @return Nothing, or why it cannot be compiled.
    [[nodiscard]] Lowered lowerLoopBody(LoopLabels const& labels, typedtree::ExprId body);

    /// As above, for a body that is not one expression.
    /// @param labels Where they go.
    /// @param writeBody Writes the body.
    /// @return What @p writeBody returned.
    [[nodiscard]] Lowered lowerLoopBody(LoopLabels const& labels, std::function<Lowered()> const& writeBody);

    /// @return Where `break` and `continue` go at this place.
    [[nodiscard]] LoopTargets const& innermostLoop() const;

    /// Finds the mark of a node that has to be checked.
    /// @param expr The node, which has to have such a mark.
    /// @param kind The kind of the mark.
    /// @return The mark; nothing if it is proven. For a redirected check, which has none, any number.
    [[nodiscard]] std::optional<typedtree::MarkId> openMark(typedtree::Expr const& expr,
                                                            typedtree::MarkKind kind) const;

    /// Writes a check, unless the mark is proven.
    /// @param expr The node with the mark.
    /// @param kind The kind of the mark.
    /// @param pushCondition Pushes an `i32` that is not 0 if the check fails. Not called for a proven mark.
    template <PlainBody Condition>
    void failIf(typedtree::Expr const& expr, typedtree::MarkKind kind, Condition const& pushCondition)
    {
        if (isRedirected(kind))
        {
            pushCondition();
            _code.ifThen(_redirection->instead);
            return;
        }
        if (auto const mark = openMark(expr, kind))
        {
            pushCondition();
            _code.ifThen([&] { fail(*mark); });
        }
    }

    /// Writes code in which some checks do not end the program if they fail. That is for built-ins such as
    /// `checkedAdd`, which have no marks for them.
    /// @param kinds The kinds of these checks; must outlive the call.
    /// @param instead Writes what happens instead. Control must not get behind it.
    /// @param body Writes the code.
    /// @return What @p body returned.
    [[nodiscard]] Lowered redirectChecks(std::span<typedtree::MarkKind const> kinds,
                                         std::function<void()> instead,
                                         std::function<Lowered()> const& body);

    /// @param kind The kind of a check.
    /// @return Whether redirectChecks() decides what happens if it fails.
    [[nodiscard]] bool isRedirected(typedtree::MarkKind kind) const
    {
        return _redirection && std::ranges::contains(_redirection->kinds, kind);
    }

    /// Ends the program because of a failed check.
    /// @param mark The mark.
    void fail(typedtree::MarkId mark);

  private:
    ModuleContext& _module;
    FunctionBuilder& _code;
    Representation _result;
    BodyKind _kind;
    Countdown _countdown;
    Exits _exits;
    std::map<typedtree::LocalId, LocalStorage> _locals;
    typedtree::ExprId _current {};                                           ///< See current().
    std::map<typedtree::ExprId, std::pair<Representation, Temporary>> _held; ///< See hold().
    std::map<std::pair<typedtree::ExprId, uint32_t>, Locals> _behind;        ///< See noteBehind().
    std::vector<Local> _descriptions;                                        ///< See setDescriptions().
    Locals _passed;                                                          ///< See passAtStart().
    SequenceCode* _sequence = nullptr;                                       ///< See setSequence().
    FunctionsForRuntime* _functionsForRuntime = nullptr; ///< See setFunctionsForRuntime().
    std::vector<LoopTargets> _loops;       ///< The loops around the next instruction, outermost first.
    std::deque<typedtree::Expr> _invented; ///< What invent() made; never move.

    /// See redirectChecks().
    struct Redirection
    {
        std::span<typedtree::MarkKind const> kinds;
        std::function<void()> instead;
    };

    std::optional<Redirection> _redirection; ///< The one for the code being written.
};

/// Writes the code of one kind of node.
using LowerFunction = Lowered (*)(Lowering&, typedtree::Expr const&);

/// Says how one kind of node is lowered.
struct LoweringRule
{
    std::size_t kind;    ///< Its position in typedtree::ExprKind.
    LowerFunction lower; ///< Writes its code.
};

/// The position of one kind of node in typedtree::ExprKind.
/// @tparam Node The kind.
template <typename Node>
inline constexpr auto KindPosition = []<std::size_t... Positions>(std::index_sequence<Positions...>) {
    return ((std::is_same_v<Node, std::variant_alternative_t<Positions, typedtree::ExprKind>> ? Positions : 0)
            + ...);
}(std::make_index_sequence<std::variant_size_v<typedtree::ExprKind>> {});

/// Makes the rule for one kind of node.
/// @tparam Node The kind, one of typedtree::ExprKind.
/// @tparam Function Writes its code. Gets the lowering of the function, the expression and its kind.
/// @return The rule.
template <typename Node, Lowered (*Function)(Lowering&, typedtree::Expr const&, Node const&)>
[[nodiscard]] constexpr LoweringRule rule()
{
    return { .kind = KindPosition<Node>, .lower = [](Lowering& lowering, typedtree::Expr const& expr) {
                return Function(lowering, expr, std::get<Node>(expr.kind));
            } };
}

/// Writes the code of a node as if values were collected.
/// @param kind The position of its kind in typedtree::ExprKind.
/// @param lowering The function under construction.
/// @param expr The node.
/// @return Nothing, or why it cannot be compiled.
[[nodiscard]] Lowered lowerCollected(std::size_t kind, Lowering& lowering, typedtree::Expr const& expr);

/// The rule for a kind of node if values are collected.
/// @tparam Node The kind.
template <typename Node>
[[nodiscard]] Lowered collectedRule(Lowering& lowering, typedtree::Expr const& expr)
{
    return lowerCollected(KindPosition<Node>, lowering, expr);
}

/// Says how calls of a built-in with the home BuiltinHome::InPlace are lowered.
struct BuiltinRule
{
    std::string_view name; ///< Its name in the catalogue.
    LowerFunction lower;   ///< Writes the code of a call, whose arguments are the children of the expression.
};

/// Finds the function that lowers the calls of a built-in.
/// @param name The name of a built-in with the home BuiltinHome::InPlace.
/// @return The function.
[[nodiscard]] LowerFunction builtinInPlace(std::string_view name);

/// @return The rules for literals, arithmetic, comparison and logic.
[[nodiscard]] std::span<LoweringRule const> numberRules() noexcept;
/// @return The rules for built-ins that compute with numbers.
[[nodiscard]] std::span<BuiltinRule const> numberBuiltins() noexcept;
/// Pushes a top-level value of a prompt command, its own or that of an earlier one. The shell can have
/// released it, see runtime::Session::release(). Then a check fails.
/// @param lowering The function under construction.
/// @param storage Where the value lives.
void readKept(Lowering& lowering, LocalStorage const& storage);
/// @return The rules for locals and control flow.
[[nodiscard]] std::span<LoweringRule const> controlRules() noexcept;
/// @return The rules for literals of strings.
[[nodiscard]] std::span<LoweringRule const> stringRules() noexcept;
/// @return The rules for built-ins that compute with strings.
[[nodiscard]] std::span<BuiltinRule const> stringBuiltins() noexcept;
/// @return The rules for built-ins that run functions on other threads.
[[nodiscard]] std::span<BuiltinRule const> threadBuiltins() noexcept;
/// Writes the arms of a `tryWith`, which are those of a `match`.
/// @param lowering The function under construction.
/// @param arms The arms.
/// @param pushValue Pushes the value caught.
/// @param result How the values of the arms look.
/// @param done Where an arm goes with its value. Control does not get behind the arms.
/// @return Nothing, or why they cannot be compiled.
[[nodiscard]] Lowered lowerHandlers(Lowering& lowering,
                                    std::span<typedtree::Arm const> arms,
                                    std::function<void()> const& pushValue,
                                    Representation const& result,
                                    Label done);
/// Closes a resource, and prints the error if there is one.
/// @param lowering The function under construction.
/// @param close The closing function of its type.
/// @param resource An expression whose value is the resource.
/// @param range The place for the code and for messages.
/// @return Nothing, or why it cannot be compiled.
[[nodiscard]] Lowered closeResource(Lowering& lowering,
                                    typedtree::Target const& close,
                                    typedtree::ExprKind resource,
                                    typedtree::SourceRange range);
/// @return The rules for blocks, for cleanup and for early exits.
[[nodiscard]] std::span<LoweringRule const> cleanupRules() noexcept;
/// @return The rules for `match`.
[[nodiscard]] std::span<LoweringRule const> patternRules() noexcept;
/// Writes the body of an arm.
using LowerBody = std::function<Lowered(typedtree::ExprId)>;
/// Lowers a `match` whose arms may do something else than to leave their value.
/// @param lowering The function under construction.
/// @param expr The `match`.
/// @param writeBody Writes the body of an arm, in the representation of the whole. If empty, that is done as
///                  for any expression.
/// @return Nothing, or why it cannot be compiled.
[[nodiscard]] Lowered lowerMatchWith(Lowering& lowering,
                                     typedtree::Expr const& expr,
                                     LowerBody const& writeBody);
/// @return The rules for loops.
[[nodiscard]] std::span<LoweringRule const> loopRules() noexcept;
/// @return The rules for lists, tuples, records and unions.
[[nodiscard]] std::span<LoweringRule const> dataRules() noexcept;
/// @return The rules for other built-ins that depend on number types.
[[nodiscard]] std::span<BuiltinRule const> libraryBuiltins() noexcept;
/// @return The rules for the built-ins of the prompt.
[[nodiscard]] std::span<BuiltinRule const> promptBuiltins() noexcept;
/// @return The rules for built-ins that build lists.
[[nodiscard]] std::span<BuiltinRule const> dataBuiltins() noexcept;
/// Pushes the object of a literal. It is made when it is first evaluated and then kept: it never changes, so
/// nobody can tell, and a global costs less than to allocate and copy each time.
/// @param lowering The function under construction.
/// @param runtimeType The type of the object in runtime.wat, without `$`.
/// @param text The literal; equal ones of one type share the object.
/// @param pushNew Pushes a new object.
void emitKeptLiteral(Lowering& lowering,
                     std::string_view runtimeType,
                     std::string const& text,
                     std::function<void()> const& pushNew);
/// Pushes a string that is known when the module is compiled.
/// @param lowering The function under construction.
/// @param literal The string.
void pushLiteral(Lowering& lowering, std::string const& literal);
/// Compares the two strings on the stack.
/// @param lowering The function under construction.
/// @param op How to compare them.
void emitStringComparison(Lowering& lowering, typedtree::CompareOp op);
/// Pushes the value of a function that has a name in the tree.
/// @param lowering The function under construction.
/// @param target The function.
/// @param arguments The types of the first arguments, if some are given.
/// @param expr The expression with the value, or with what the function becomes with the first arguments.
/// @return Nothing, or why it cannot be compiled.
[[nodiscard]] Lowered pushFunctionValue(Lowering& lowering,
                                        typedtree::Target const& target,
                                        std::vector<typedtree::TypeId> arguments,
                                        typedtree::Expr const& expr);
/// @return The rules for calls and function values.
[[nodiscard]] std::span<LoweringRule const> functionRules() noexcept;
/// @return The rule for `command`.
[[nodiscard]] std::span<LoweringRule const> commandRules() noexcept;

} // namespace endo::codegen
