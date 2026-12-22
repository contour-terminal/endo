// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <compare>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/NameSection.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>

namespace endo::codegen
{

/// Isoline's description of WebAssembly: types, instructions, modules.
namespace wasm = isoline::binary;

/// A type of a ModuleBuilder's module. Unlike the other references it is also the type's final index,
/// because types cannot be imported and so never move.
enum class TypeRef : uint32_t
{
};

/// A function of a ModuleBuilder's module, imported or defined. Not its index: that is known only once every
/// import is (ModuleBuilder::indexOf).
enum class FunctionRef : uint32_t
{
};

/// A global of a ModuleBuilder's module, imported or defined. Not its index.
enum class GlobalRef : uint32_t
{
};

/// An exception tag of a ModuleBuilder's module, imported or defined. Not its index.
enum class TagRef : uint32_t
{
};

/// The type of references to @p type that are never null: `(ref $type)`.
/// @param type The type referred to.
/// @return The reference type.
[[nodiscard]] constexpr wasm::ValueType refTo(TypeRef type) noexcept
{
    return wasm::concreteRef(std::to_underlying(type), wasm::Nullable::No);
}

/// The type of references to @p type that may be null: `(ref null $type)`.
/// @param type The type referred to.
/// @return The reference type.
[[nodiscard]] constexpr wasm::ValueType refOrNullTo(TypeRef type) noexcept
{
    return wasm::concreteRef(std::to_underlying(type), wasm::Nullable::Yes);
}

/// Where in a source file something stands. To be replaced by the typed tree's.
struct SourceRange
{
    uint32_t startLine = 0;   ///< The line it starts in.
    uint32_t startColumn = 0; ///< The column it starts at.
    uint32_t endLine = 0;     ///< The line it ends in.
    uint32_t endColumn = 0;   ///< The column it ends at.

    bool operator==(SourceRange const&) const = default;
};

/// A mistake in the code generator: a builder was used in a way that cannot give a correct module. Never the
/// fault of the program being compiled. The builders are not usable afterwards.
class BuilderMisuse: public std::logic_error
{
  public:
    using std::logic_error::logic_error;
};

class FunctionBuilder;

/// A local of a function under construction, parameters included. Only the FunctionBuilder that made it
/// accepts it.
class Local
{
  private:
    friend class FunctionBuilder;

    Local(FunctionBuilder const& function, uint32_t index) noexcept: _function { &function }, _index { index }
    {
    }

    FunctionBuilder const* _function; ///< The function it belongs to.
    uint32_t _index;                  ///< Its index there, parameters first.
};

/// Where a branch goes: the end of a block, `if` or `try_table`, or the start of a loop. Valid only while the
/// body of its construct is being written, by the FunctionBuilder that made it.
class Label
{
  private:
    friend class FunctionBuilder;

    Label(FunctionBuilder const& function, uint32_t construct) noexcept:
        _function { &function }, _construct { construct }
    {
    }

    FunctionBuilder const* _function; ///< The function it belongs to.
    uint32_t _construct;              ///< The number of its construct there; never used twice.
};

/// What a construct takes from the operand stack and leaves there. Written `{}` for nothing, a value type for
/// one result, and a function type, given as TypeRef, for everything else.
class BlockShape
{
  public:
    /// Takes nothing and leaves nothing.
    BlockShape() = default;

    /// Takes nothing and leaves one value.
    /// @param result Its type.
    BlockShape(wasm::ValueType result) noexcept:
        _type { .kind = wasm::BlockType::Kind::Value, .value = result, .typeIndex = 0 }
    {
    }

    /// Takes the parameters of a function type and leaves its results.
    /// @param signature The function type.
    BlockShape(TypeRef signature) noexcept:
        _type { .kind = wasm::BlockType::Kind::TypeIndex,
                .value = {},
                .typeIndex = std::to_underlying(signature) }
    {
    }

    /// The shape as Isoline describes it.
    /// @return The block type.
    [[nodiscard]] wasm::BlockType const& type() const noexcept { return _type; }

  private:
    wasm::BlockType _type;
};

/// One handler of a `try_table`: which exceptions it catches and where it goes with them. Made by catchTag(),
/// catchTagRef(), catchAll() and catchAllRef().
struct Handler
{
    wasm::CatchKind kind;      ///< What it catches and what it hands to the target.
    std::optional<TagRef> tag; ///< The tag it catches; none if it catches everything.
    Label target;              ///< Where it goes, a construct around the `try_table`.
};

/// Catches the exceptions of @p tag; @p target gets their payload.
/// @param tag The tag.
/// @param target Where to go.
/// @return The handler.
[[nodiscard]] inline Handler catchTag(TagRef tag, Label target) noexcept
{
    return Handler { .kind = wasm::CatchKind::Catch, .tag = tag, .target = target };
}

/// Catches the exceptions of @p tag; @p target gets their payload and then the exception (`exnref`).
/// @param tag The tag.
/// @param target Where to go.
/// @return The handler.
[[nodiscard]] inline Handler catchTagRef(TagRef tag, Label target) noexcept
{
    return Handler { .kind = wasm::CatchKind::CatchRef, .tag = tag, .target = target };
}

/// Catches every exception; @p target gets nothing.
/// @param target Where to go.
/// @return The handler.
[[nodiscard]] inline Handler catchAll(Label target) noexcept
{
    return Handler { .kind = wasm::CatchKind::CatchAll, .tag = std::nullopt, .target = target };
}

/// Catches every exception; @p target gets the exception (`exnref`).
/// @param target Where to go.
/// @return The handler.
[[nodiscard]] inline Handler catchAllRef(Label target) noexcept
{
    return Handler { .kind = wasm::CatchKind::CatchAllRef, .tag = std::nullopt, .target = target };
}

class ExpressionBuilder;

/// Restores a builder's source range when it goes out of scope (ExpressionBuilder::within).
class [[nodiscard]] RangeScope
{
  public:
    /// Sets the range of @p builder until this object is destroyed.
    /// @param builder The builder, which has to outlive this object.
    /// @param range The range.
    RangeScope(ExpressionBuilder& builder, SourceRange range) noexcept;

    RangeScope(RangeScope const&) = delete;
    RangeScope& operator=(RangeScope const&) = delete;
    RangeScope(RangeScope&&) = delete;
    RangeScope& operator=(RangeScope&&) = delete;
    ~RangeScope();

  private:
    ExpressionBuilder& _builder;
    SourceRange _previous;
};

/// Writes a sequence of instructions without locals and control flow: the initial value of a global, and the
/// part of FunctionBuilder that both share.
///
/// Every emit() checks that the instruction takes what it is given, and throws BuilderMisuse if not. Whether
/// the operands on the stack have the right types is left to Isoline's validator.
class ExpressionBuilder
{
  public:
    ExpressionBuilder() = default;
    ExpressionBuilder(ExpressionBuilder const&) = delete;
    ExpressionBuilder& operator=(ExpressionBuilder const&) = delete;
    ExpressionBuilder(ExpressionBuilder&&) = delete;
    ExpressionBuilder& operator=(ExpressionBuilder&&) = delete;
    ~ExpressionBuilder() = default;

    /// Sets the source range of all following instructions. A construct does not restore it at its end.
    /// @param range The range.
    void at(SourceRange range) noexcept { _range = range; }

    /// Sets the source range of the following instructions until the result goes out of scope, which restores
    /// the old one.
    /// @param range The range.
    /// @return The object to keep for as long as the range is to hold.
    [[nodiscard]] RangeScope within(SourceRange range) noexcept { return RangeScope { *this, range }; }

    /// The source range of every instruction so far, by the instruction's index.
    /// @return The ranges, valid until the next instruction.
    [[nodiscard]] std::span<SourceRange const> ranges() const noexcept { return _ranges; }

    /// Appends an instruction that needs nothing but its operands on the stack, such as `i32.add`.
    /// @param opcode The instruction.
    void emit(wasm::Opcode opcode);

    /// Appends `call`, `return_call` or `ref.func`. The function need not have a body yet.
    /// @param opcode The instruction.
    /// @param function The function.
    void emit(wasm::Opcode opcode, FunctionRef function);

    /// Appends `global.get` or `global.set`.
    /// @param opcode The instruction.
    /// @param global The global.
    void emit(wasm::Opcode opcode, GlobalRef global);

    /// Appends `throw`.
    /// @param opcode The instruction.
    /// @param tag The exception's tag.
    void emit(wasm::Opcode opcode, TagRef tag);

    /// Appends an instruction for a type, such as `call_ref`, `struct.new` or `array.get`.
    /// @param opcode The instruction.
    /// @param type The type.
    void emit(wasm::Opcode opcode, TypeRef type);

    /// Appends an instruction for a type and a number: the field of `struct.get` and `struct.set`, the length
    /// of `array.new_fixed`.
    /// @param opcode The instruction.
    /// @param type The type.
    /// @param number The field or the length.
    void emit(wasm::Opcode opcode, TypeRef type, uint32_t number);

    /// Appends `array.copy`.
    /// @param opcode The instruction.
    /// @param destination The type of the array written to.
    /// @param source The type of the array read from.
    void emit(wasm::Opcode opcode, TypeRef destination, TypeRef source);

    /// Appends an instruction for a reference type: `ref.null`, `ref.test`, `ref.cast` and their forms that
    /// accept null. Whether @p type may be null has to agree with the instruction.
    /// @param opcode The instruction.
    /// @param type The reference type.
    void emit(wasm::Opcode opcode, wasm::ValueType type);

    /// Appends `i32.const`.
    /// @param value The number.
    void constI32(int32_t value);

    /// Appends `i64.const`.
    /// @param value The number.
    void constI64(int64_t value);

    /// Appends `f32.const`.
    /// @param value The number; the payload of a nan is kept.
    void constF32(float value);

    /// Appends `f64.const`.
    /// @param value The number; the payload of a nan is kept.
    void constF64(double value);

  protected:
    /// Appends @p instruction, with the current range.
    /// @param instruction The instruction. References to functions, globals and tags are not indices yet.
    void append(wasm::Instruction const& instruction);

    /// The instructions so far.
    /// @return The instructions, which may be changed but not added to.
    [[nodiscard]] std::span<wasm::Instruction> instructions() noexcept { return _instructions; }

    /// Ends the sequence and hands it out; nothing can be appended any more.
    /// @return The instructions with the closing `end`.
    [[nodiscard]] std::vector<wasm::Instruction> takeInstructions();

  private:
    friend class ModuleBuilder;
    friend class RangeScope;

    /// Whether more instructions may follow.
    enum class Stage : uint8_t
    {
        Open,  ///< Yes.
        Ended, ///< No: the instructions were handed out.
    };

    std::vector<wasm::Instruction> _instructions; ///< The instructions; moved out at the end.
    std::vector<SourceRange> _ranges;             ///< The range of each; stays.
    SourceRange _range;                           ///< The range of the next one.
    Stage _stage = Stage::Open;                   ///< Whether more may follow.
};

/// A local for passing use, which goes back to its function for reuse when this object is destroyed
/// (FunctionBuilder::temporary). A moved-from object holds none.
class [[nodiscard]] Temporary
{
  public:
    Temporary(Temporary const&) = delete;
    Temporary& operator=(Temporary const&) = delete;

    /// Takes over the local of @p other.
    /// @param other The object that no longer holds it.
    Temporary(Temporary&& other) noexcept:
        _function { std::exchange(other._function, nullptr) }, _local { other._local }, _type { other._type }
    {
    }

    Temporary& operator=(Temporary&&) = delete;
    ~Temporary();

    /// The local. It must not be used once this object is gone: somebody else may have it then.
    /// @return The local.
    [[nodiscard]] Local local() const noexcept { return _local; }

    /// The local, so that this object can stand wherever a local can.
    operator Local() const noexcept { return _local; }

  private:
    friend class FunctionBuilder;

    Temporary(FunctionBuilder& function, Local local, wasm::ValueType type) noexcept:
        _function { &function }, _local { local }, _type { type }
    {
    }

    FunctionBuilder* _function; ///< The function to give it back to; null once moved from.
    Local _local;               ///< The local.
    wasm::ValueType _type;      ///< Its type.
};

namespace detail
{
    /// Whether a type is `std::expected<void, E>`.
    template <typename Type>
    inline constexpr auto IsFallible = false;
    template <typename Error>
    inline constexpr auto IsFallible<std::expected<void, Error>> = true;

    /// Writes the body of a construct, whose label it gets if it takes one.
    template <typename Body>
    auto writeBody(Body const& body, [[maybe_unused]] Label label)
    {
        if constexpr (std::invocable<Body const&, Label>)
            return body(label);
        else
            return body();
    }

    /// What the callable @p Body returns.
    template <typename Body>
    using Outcome = decltype(writeBody(std::declval<Body const&>(), std::declval<Label>()));
} // namespace detail

/// A callable that writes the body of a construct. It takes the construct's Label, or nothing if it does not
/// need it. It returns nothing, or a `std::expected<void, E>`, which the construct then returns.
template <typename Body>
concept ConstructBody =
    (std::invocable<Body const&, Label> || std::invocable<Body const&>)
    && (std::is_void_v<detail::Outcome<Body>> || detail::IsFallible<detail::Outcome<Body>>);

/// The body of a function under construction. Made by ModuleBuilder::addFunction().
///
/// Blocks, loops, `if` and `try_table` take a callable that writes their body, so none can be left open, and
/// hand it a Label for branches. A body that reports an error with `std::expected` is closed all the same,
/// but the module is of no use then.
class FunctionBuilder: public ExpressionBuilder
{
  public:
    /// Starts an empty body.
    /// @param self The function's reference.
    /// @param type Its type.
    /// @param signature What that type says.
    /// @param name Its name for debugging; may be empty.
    FunctionBuilder(FunctionRef self, TypeRef type, wasm::FuncType const& signature, std::string_view name);

    /// The function, to call it, refer to it or export it.
    /// @return Its reference.
    [[nodiscard]] FunctionRef ref() const noexcept { return _self; }

    /// The function's name for debugging.
    /// @return The name; empty if it has none.
    [[nodiscard]] std::string const& name() const noexcept { return _name; }

    // ---- Locals

    /// One of the function's parameters.
    /// @param index Which one, from 0.
    /// @return The parameter.
    [[nodiscard]] Local parameter(uint32_t index) const;

    /// Adds a local. It starts as zero or null; one whose type has no null has to be set before it is read.
    /// @param type Its type.
    /// @param name Its name in the source; empty for one the source does not have.
    /// @return The local.
    [[nodiscard]] Local local(wasm::ValueType type, std::string_view name = {});

    /// Lends a local without a name until the result is destroyed. It may have been used before, so its first
    /// value is anything: set it before reading it.
    /// @param type Its type.
    /// @return The object that holds the local. This builder has to outlive it.
    [[nodiscard]] Temporary temporary(wasm::ValueType type);

    /// Gives a parameter or a local its name in the source, for debugging.
    /// @param local The local.
    /// @param name Its name.
    void setName(Local local, std::string_view name);

    /// The names of the parameters and locals that have one, by index.
    /// @return Index and name of each, by ascending index.
    [[nodiscard]] std::vector<wasm::NameAssoc> localNames() const;

    // ---- Instructions

    using ExpressionBuilder::emit;

    /// Appends `local.get`, `local.set` or `local.tee`.
    /// @param opcode The instruction.
    /// @param local A local of this function.
    void emit(wasm::Opcode opcode, Local local);

    /// Appends an instruction that branches: `br`, `br_if`, `br_on_null` or `br_on_non_null`.
    /// @param opcode The instruction.
    /// @param target Where to.
    void emit(wasm::Opcode opcode, Label target);

    /// Appends `br_on_cast` or `br_on_cast_fail`.
    /// @param opcode The instruction.
    /// @param target Where to.
    /// @param from The type of the reference on the stack.
    /// @param to The type it is cast to.
    void emit(wasm::Opcode opcode, Label target, wasm::ValueType from, wasm::ValueType to);

    /// Appends `select` for operands of any type, references included.
    /// @param type The type of both operands.
    void select(wasm::ValueType type);

    // ---- Control flow

    /// Branches to @p target.
    /// @param target Where to.
    void branch(Label target) { emit(wasm::Opcode::Br, target); }

    /// Branches to @p target if the `i32` on the stack is not 0.
    /// @param target Where to.
    void branchIf(Label target) { emit(wasm::Opcode::BrIf, target); }

    /// Branches to the target with the number on the stack (`br_table`).
    /// @param targets The targets, from number 0.
    /// @param otherwise Where to go with every other number.
    void branchTable(std::span<Label const> targets, Label otherwise);

    /// Writes a block. Its label is its end.
    /// @param shape What it takes and leaves.
    /// @param body Writes its body.
    /// @return What @p body returned.
    template <ConstructBody Body>
    auto block(BlockShape shape, Body const& body)
    {
        return construct(open(wasm::Opcode::Block, shape), body);
    }

    /// Writes a loop. Its label is its start; without a branch there it runs once.
    /// @param shape What it takes and leaves.
    /// @param body Writes its body.
    /// @return What @p body returned.
    template <ConstructBody Body>
    auto loop(BlockShape shape, Body const& body)
    {
        return construct(open(wasm::Opcode::Loop, shape), body);
    }

    /// Writes an `if` without `else`, which takes an `i32` from the stack and leaves nothing. Its label is
    /// its end.
    /// @param then Writes what happens if the number is not 0.
    /// @return What @p then returned.
    template <ConstructBody Body>
    auto ifThen(Body const& then)
    {
        return construct(open(wasm::Opcode::If, {}), then);
    }

    /// Writes an `if` with `else`, which takes an `i32` from the stack first. The label of both parts is the
    /// end of the whole.
    /// @param shape What it takes besides the `i32`, and what it leaves.
    /// @param then Writes what happens if the number is not 0.
    /// @param otherwise Writes what happens if it is 0. Not called if @p then returned an error.
    /// @return The first error returned, if the parts can return one.
    template <ConstructBody Then, ConstructBody Otherwise>
        requires std::same_as<detail::Outcome<Then>, detail::Outcome<Otherwise>>
    auto ifElse(BlockShape shape, Then const& then, Otherwise const& otherwise)
    {
        auto const label = open(wasm::Opcode::If, shape);
        if constexpr (std::is_void_v<detail::Outcome<Then>>)
        {
            detail::writeBody(then, label);
            startElse();
            return construct(label, otherwise);
        }
        else
        {
            if (auto outcome = detail::writeBody(then, label); !outcome)
            {
                close();
                return outcome;
            }
            startElse();
            return construct(label, otherwise);
        }
    }

    /// Writes a `try_table`. Its label is its end; the handlers go to constructs around it.
    /// @param shape What it takes and leaves.
    /// @param handlers What it catches, in the order they are tried.
    /// @param body Writes its body.
    /// @return What @p body returned.
    template <ConstructBody Body>
    auto tryTable(BlockShape shape, std::vector<Handler> const& handlers, Body const& body)
    {
        return construct(openTryTable(shape, handlers), body);
    }

  private:
    friend class ModuleBuilder;
    friend class Temporary;

    /// A construct whose body is being written.
    struct Construct
    {
        uint32_t number;                   ///< Its number, which its Label holds.
        uint32_t opener;                   ///< The index of its first instruction.
        std::optional<uint32_t> elseIndex; ///< The index of its `else`, once there is one.
    };

    /// Opens a construct.
    [[nodiscard]] Label open(wasm::Opcode opcode, BlockShape shape);
    /// Opens a `try_table`.
    [[nodiscard]] Label openTryTable(BlockShape shape, std::vector<Handler> const& handlers);
    /// Appends @p instruction, which opens a construct.
    [[nodiscard]] Label openWith(wasm::Instruction instruction, BlockShape shape);
    /// Starts the `else` of the innermost construct.
    void startElse();
    /// Ends the innermost construct.
    void close();

    /// Writes the body of the innermost construct and ends it.
    template <typename Body>
    auto construct(Label label, Body const& body)
    {
        if constexpr (std::is_void_v<detail::Outcome<Body>>)
        {
            detail::writeBody(body, label);
            close();
        }
        else
        {
            auto outcome = detail::writeBody(body, label);
            close();
            return outcome;
        }
    }

    /// How many constructs lie between the next instruction and that of @p label.
    [[nodiscard]] uint32_t depthOf(Label label) const;
    /// The function as messages name it.
    [[nodiscard]] std::string described() const;
    /// Checks that the body can be ended.
    void requireComplete() const;
    /// The index of @p local, after checking that it is one of this function's.
    [[nodiscard]] uint32_t indexOf(Local local) const;
    /// Ends the body and hands it out.
    [[nodiscard]] wasm::Function finish();

    FunctionRef _self;                 ///< The function's reference.
    TypeRef _type;                     ///< The function's type.
    uint32_t _parameterCount;          ///< How many parameters it has.
    std::size_t _resultCount;          ///< How many results it has.
    std::string _name;                 ///< Its name, or empty.
    std::vector<Construct> _open;      ///< The constructs around the next instruction, outermost first.
    uint32_t _constructCount = 0;      ///< How many constructs there were so far.
    std::vector<wasm::LocalRun> _runs; ///< The added locals.
    uint32_t _localCount = 0;          ///< How many locals were added.
    std::map<uint32_t, std::string> _localNames;               ///< The names of locals, by index.
    std::map<wasm::ValueType, std::vector<Local>> _freeLocals; ///< Temporaries given back, by type.
    std::vector<uint32_t> _brTableLabels;                      ///< See wasm::Function::brTableLabels.
    std::vector<wasm::ValueType> _selectTypes;                 ///< See wasm::Function::selectTypes.
    std::vector<wasm::CatchClause>
        _catchClauses; ///< See wasm::Function::catchClauses; tags are no indices yet.
};

} // namespace endo::codegen
