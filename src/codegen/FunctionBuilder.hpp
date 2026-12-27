// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <compare>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <codegen/InstructionRole.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/NameSection.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <typedtree/Tree.hpp>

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

/// A data segment of a ModuleBuilder's module. Like TypeRef it is also the final index.
enum class DataRef : uint32_t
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

/// A mistake in the code generator: a builder was used in a way that cannot give a correct module. Never the
/// fault of the program being compiled. The builders are not usable afterwards.
class BuilderMisuse: public std::logic_error
{
  public:
    using std::logic_error::logic_error;
};

class FunctionBuilder;

/// A local of a function under construction, parameters included. Only the FunctionBuilder that made it
/// accepts it, and one taken from a Temporary only until that hands it back.
class Local
{
  private:
    friend class FunctionBuilder;
    friend class Temporary;

    /// The loan of a local that is not lent but belongs to the function's code for good.
    static constexpr auto NotLent = uint32_t { 0 };
    /// The loan of a Temporary that was moved from: over from the start.
    static constexpr auto LoanOver = std::numeric_limits<uint32_t>::max();

    Local(FunctionBuilder const& function, uint32_t index, uint32_t loan = NotLent) noexcept:
        _function { &function }, _index { index }, _loan { loan }
    {
    }

    FunctionBuilder const* _function; ///< The function it belongs to.
    uint32_t _index;                  ///< Its index there, parameters first.
    uint32_t _loan;                   ///< The number of the loan it was taken from; no number is used twice.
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
    /// @param catchKind What it catches and what it hands to the target.
    /// @param caught The tag it catches; none if it catches everything.
    /// @param label Where it goes, a construct around the `try_table`.
    Handler(wasm::CatchKind catchKind, std::optional<TagRef> caught, Label label) noexcept:
        kind { catchKind }, tag { caught }, target { label }
    {
    }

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
    return Handler { wasm::CatchKind::Catch, tag, target };
}

/// Catches the exceptions of @p tag; @p target gets their payload and then the exception (`exnref`).
/// @param tag The tag.
/// @param target Where to go.
/// @return The handler.
[[nodiscard]] inline Handler catchTagRef(TagRef tag, Label target) noexcept
{
    return Handler { wasm::CatchKind::CatchRef, tag, target };
}

/// Catches every exception; @p target gets nothing.
/// @param target Where to go.
/// @return The handler.
[[nodiscard]] inline Handler catchAll(Label target) noexcept
{
    return Handler { wasm::CatchKind::CatchAll, std::nullopt, target };
}

/// Catches every exception; @p target gets the exception (`exnref`).
/// @param target Where to go.
/// @return The handler.
[[nodiscard]] inline Handler catchAllRef(Label target) noexcept
{
    return Handler { wasm::CatchKind::CatchAllRef, std::nullopt, target };
}

/// Asks whether the program is to end. See ModuleBuilder::checkEverywhere().
struct EndCheck
{
    GlobalRef isWanted; ///< An `i32` that is not 0 while it makes sense to ask.
    FunctionRef ask;    ///< Asks, and throws if the program is to end. Has neither parameters nor results.
};

class ExpressionBuilder;

/// Restores a builder's source range and role when it goes out of scope (ExpressionBuilder::within).
class [[nodiscard]] RangeScope
{
  public:
    /// Sets the range of @p builder until this object is destroyed.
    /// @param builder The builder, which has to outlive this object.
    /// @param range The range.
    /// @param role What the instructions do for it.
    RangeScope(ExpressionBuilder& builder, typedtree::SourceRange range, InstructionRole role) noexcept;

    RangeScope(RangeScope const&) = delete;
    RangeScope& operator=(RangeScope const&) = delete;
    RangeScope(RangeScope&&) = delete;
    RangeScope& operator=(RangeScope&&) = delete;
    ~RangeScope();

  private:
    ExpressionBuilder& _builder;
    typedtree::SourceRange _previous;
    InstructionRole _previousRole;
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
    void at(typedtree::SourceRange range) noexcept { _range = range; }

    /// Sets the source range of the following instructions until the result goes out of scope, which restores
    /// the old one.
    /// @param range The range.
    /// @param role What they do for it.
    /// @return The object to keep for as long as the range is to hold.
    [[nodiscard]] RangeScope within(typedtree::SourceRange range,
                                    InstructionRole role = InstructionRole::Added) noexcept
    {
        return RangeScope { *this, range, role };
    }

    /// Marks the following instructions as added, until the result goes out of scope. They keep the range.
    /// @return The object to keep for as long as that is to hold.
    [[nodiscard]] RangeScope adding() noexcept { return within(_range); }

    /// Marks all following instructions as added, whatever within() says: the source has no such function.
    void addOnly() noexcept { _isAddedOnly = true; }

    /// The source range of every instruction so far, by the instruction's index.
    /// @return The ranges, valid until the next instruction.
    [[nodiscard]] std::span<typedtree::SourceRange const> ranges() const noexcept { return _ranges; }

    /// What every instruction so far does for its range, by the instruction's index. Those that only open,
    /// divide or close a block are added, whatever was said.
    /// @return The roles, valid until the next instruction.
    [[nodiscard]] std::span<InstructionRole const> roles() const noexcept { return _roles; }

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

    /// Appends `array.new_data` or `array.init_data`.
    /// @param opcode The instruction.
    /// @param type The type of the array.
    /// @param data The segment the elements come from.
    void emit(wasm::Opcode opcode, TypeRef type, DataRef data);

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

    /// Appends `call_indirect` or `return_call_indirect` for the only table of the module.
    /// @param opcode The instruction.
    /// @param type The type of the function.
    void emitCallOfTable(wasm::Opcode opcode, TypeRef type);

    /// Adds an instruction that reads or writes the memory of the module.
    /// @param opcode A load or store of an integer, whose address is a multiple of its size.
    /// @param offset What is added to the address on the stack.
    void emitAccess(wasm::Opcode opcode, uint32_t offset);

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

    /// Has a check wherever ModuleBuilder::checkEverywhere() says. Before the first instruction.
    /// @param check The check.
    void checkWith(EndCheck check) noexcept { _check = check; }

  private:
    friend class ModuleBuilder;
    friend class RangeScope;

    /// Whether more instructions may follow.
    enum class Stage : uint8_t
    {
        Open,  ///< Yes.
        Ended, ///< No: the instructions were handed out.
    };

    /// Appends @p instruction and nothing else.
    void store(wasm::Instruction const& instruction, InstructionRole role);
    /// Appends the check of checkWith() if it has to stand before @p opcode, which has @p role.
    void checkBefore(wasm::Opcode opcode, InstructionRole role);
    /// Appends the check, whose first instruction gets @p role.
    void storeCheck(EndCheck const& check, InstructionRole role);

    std::vector<wasm::Instruction> _instructions; ///< The instructions; moved out at the end.
    std::vector<typedtree::SourceRange> _ranges;  ///< The range of each; stays.
    std::vector<InstructionRole> _roles;          ///< The role of each; stays.
    typedtree::SourceRange _range {};             ///< The range of the next one; all 0 until one is set.
    InstructionRole _role {};                     ///< The role of the next one.
    bool _isAddedOnly = false;                    ///< Whether addOnly() was called.
    Stage _stage = Stage::Open;                   ///< Whether more may follow.
    std::optional<EndCheck> _check;               ///< See checkWith().
    /// The lines that have an instruction of a role, if there is a _check.
    std::set<std::pair<uint32_t, InstructionRole>> _begunLines;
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
        other._local._loan = Local::LoanOver;
    }

    Temporary& operator=(Temporary&&) = delete;
    ~Temporary();

    /// The local, for as long as this object holds it. The function refuses copies that outlive the loan.
    /// @return The local.
    [[nodiscard]] Local local() const& noexcept { return _local; }

    /// Not of an object that nobody keeps: the local would be handed back at once.
    [[nodiscard]] Local local() const&& = delete;

    /// The local, so that this object can stand wherever a local can.
    operator Local() const& noexcept { return _local; }

    /// Not of an object that nobody keeps: the local would be handed back at once.
    operator Local() const&& = delete;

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
    /// Checks that @p name is valid UTF-8, as WebAssembly demands of every name.
    /// @param name The name.
    void requireUtf8(std::string_view name);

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
/// need it, and returns nothing.
template <typename Body>
concept PlainBody = (std::invocable<Body const&, Label> || std::invocable<Body const&>)
                    && std::is_void_v<detail::Outcome<Body>>;

/// A PlainBody that can fail: it returns a `std::expected<void, E>`, which the construct returns in turn.
template <typename Body>
concept FallibleBody = (std::invocable<Body const&, Label> || std::invocable<Body const&>)
                       && detail::IsFallible<detail::Outcome<Body>>;

namespace detail
{
    /// Whether a callable is a PlainBody or a FallibleBody.
    template <typename Body>
    concept AnyBody = PlainBody<Body> || FallibleBody<Body>;

    /// What two bodies return of which at least one can fail: what that one returns. No type if both can and
    /// their errors differ.
    template <typename First, typename Second>
    struct EitherOutcome
    {
    };

    template <FallibleBody First, PlainBody Second>
    struct EitherOutcome<First, Second>
    {
        using Type = Outcome<First>;
    };

    template <PlainBody First, FallibleBody Second>
    struct EitherOutcome<First, Second>
    {
        using Type = Outcome<Second>;
    };

    template <FallibleBody First, FallibleBody Second>
        requires std::same_as<Outcome<First>, Outcome<Second>>
    struct EitherOutcome<First, Second>
    {
        using Type = Outcome<First>;
    };

    /// Writes a body of either kind; one that cannot fail succeeds.
    template <typename Result, AnyBody Body>
    Result writeFallibly(Body const& body, Label label)
    {
        if constexpr (PlainBody<Body>)
        {
            writeBody(body, label);
            return {};
        }
        else
        {
            return writeBody(body, label);
        }
    }
} // namespace detail

/// The body of a function under construction. Made by ModuleBuilder::addFunction().
///
/// Blocks, loops, `if` and `try_table` take a callable that writes their body, so none can be left open, and
/// hand it a Label for branches. A body that reports an error with `std::expected` is closed all the same,
/// but code is missing then: the module cannot be finished any more.
class FunctionBuilder: public ExpressionBuilder
{
  public:
    /// Starts an empty body.
    /// @param self The function's reference.
    /// @param type Its type.
    /// @param signature What that type says.
    /// @param name Its name for debugging; may be empty.
    /// @param check The check to have wherever ModuleBuilder::checkEverywhere() says; nothing for none.
    FunctionBuilder(FunctionRef self,
                    TypeRef type,
                    wasm::FuncType const& signature,
                    std::string_view name,
                    std::optional<EndCheck> check = std::nullopt);

    /// The function, to call it, refer to it or export it.
    /// @return Its reference.
    [[nodiscard]] FunctionRef ref() const noexcept { return _self; }

    /// The index of @p local, after checking that it is one of this function's and not handed back.
    /// @param local The local.
    /// @return Its index, parameters counted.
    [[nodiscard]] uint32_t indexOf(Local local) const;

    /// The function's name for debugging.
    /// @return The name; empty if it has none.
    [[nodiscard]] std::string const& name() const noexcept { return _name; }

    /// Says that this function does nothing, on purpose. Without it, finish() takes a body without
    /// instructions for a forgotten one.
    void leaveEmpty();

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
    /// @param local The local. Not one of a Temporary: the name would stay when others use the local.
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
    template <PlainBody Body>
    void block(BlockShape shape, Body const& body)
    {
        construct(open(wasm::Opcode::Block, shape), body);
    }

    /// As above, for a body that can fail.
    /// @return What @p body returned.
    template <FallibleBody Body>
    [[nodiscard]] detail::Outcome<Body> block(BlockShape shape, Body const& body)
    {
        return construct(open(wasm::Opcode::Block, shape), body);
    }

    /// Writes a loop. Its label is its start; without a branch there it runs once.
    /// @param shape What it takes and leaves.
    /// @param body Writes its body.
    template <PlainBody Body>
    void loop(BlockShape shape, Body const& body)
    {
        construct(open(wasm::Opcode::Loop, shape), body);
    }

    /// As above, for a body that can fail.
    /// @return What @p body returned.
    template <FallibleBody Body>
    [[nodiscard]] detail::Outcome<Body> loop(BlockShape shape, Body const& body)
    {
        return construct(open(wasm::Opcode::Loop, shape), body);
    }

    /// Writes an `if` without `else`, which takes an `i32` from the stack and leaves nothing. Its label is
    /// its end.
    /// @param then Writes what happens if the number is not 0.
    template <PlainBody Body>
    void ifThen(Body const& then)
    {
        construct(open(wasm::Opcode::If, {}), then);
    }

    /// As above, for a body that can fail.
    /// @return What @p then returned.
    template <FallibleBody Body>
    [[nodiscard]] detail::Outcome<Body> ifThen(Body const& then)
    {
        return construct(open(wasm::Opcode::If, {}), then);
    }

    /// Writes an `if` with `else`, which takes an `i32` from the stack first. The label of both parts is the
    /// end of the whole.
    /// @param shape What it takes besides the `i32`, and what it leaves.
    /// @param then Writes what happens if the number is not 0.
    /// @param otherwise Writes what happens if it is 0.
    template <PlainBody Then, PlainBody Otherwise>
    void ifElse(BlockShape shape, Then const& then, Otherwise const& otherwise)
    {
        auto const label = open(wasm::Opcode::If, shape);
        detail::writeBody(then, label);
        startElse();
        construct(label, otherwise);
    }

    /// As above, if one part or both can fail. @p otherwise is not called if @p then failed.
    /// @return The first error, if there is one.
    template <detail::AnyBody Then, detail::AnyBody Otherwise>
    [[nodiscard]] detail::EitherOutcome<Then, Otherwise>::Type ifElse(BlockShape shape,
                                                                      Then const& then,
                                                                      Otherwise const& otherwise)
    {
        using Result = detail::EitherOutcome<Then, Otherwise>::Type;
        auto const label = open(wasm::Opcode::If, shape);
        if (auto outcome = detail::writeFallibly<Result>(then, label); !outcome)
        {
            closeFailed();
            return outcome;
        }
        startElse();
        return construct(label, [&] { return detail::writeFallibly<Result>(otherwise, label); });
    }

    /// Writes a `try_table`. Its label is its end; the handlers go to constructs around it.
    /// @param shape What it takes and leaves.
    /// @param handlers What it catches, in the order they are tried.
    /// @param body Writes its body.
    template <PlainBody Body>
    void tryTable(BlockShape shape, std::vector<Handler> const& handlers, Body const& body)
    {
        construct(openTryTable(shape, handlers), body);
    }

    /// As above, for a body that can fail.
    /// @return What @p body returned.
    template <FallibleBody Body>
    [[nodiscard]] detail::Outcome<Body> tryTable(BlockShape shape,
                                                 std::vector<Handler> const& handlers,
                                                 Body const& body)
    {
        return construct(openTryTable(shape, handlers), body);
    }

  private:
    friend class ModuleBuilder;
    friend class Temporary;

    /// A construct whose body is being written.
    struct Construct
    {
        uint32_t number = 0;               ///< Its number, which its Label holds.
        uint32_t opener = 0;               ///< The index of its first instruction.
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
    /// Ends the innermost construct, whose body reported an error, and remembers that code is missing.
    void closeFailed();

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
            if (outcome)
                close();
            else
                closeFailed();
            return outcome;
        }
    }

    /// Whether the body is meant to have no instructions.
    enum class Emptiness : uint8_t
    {
        Unintended, ///< No: it was forgotten if it has none.
        Intended,   ///< Yes, leaveEmpty() said so.
    };

    /// Whether all code is there.
    enum class Completeness : uint8_t
    {
        Complete,   ///< Yes, as far as it was written.
        Incomplete, ///< No: a body reported an error.
    };

    /// How many constructs lie between the next instruction and that of @p label.
    [[nodiscard]] uint32_t depthOf(Label label) const;
    /// The function as messages name it.
    [[nodiscard]] std::string described() const;
    /// Checks that the body can be ended.
    void requireComplete() const;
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
    std::map<uint32_t, std::string> _localNames;                  ///< The names of locals, by index.
    std::map<wasm::ValueType, std::vector<uint32_t>> _freeLocals; ///< Temporaries given back, by type.
    std::map<uint32_t, uint32_t> _loans;          ///< The loan of every local that is lent now, by index.
    uint32_t _loanCount = 0;                      ///< How many loans there were so far.
    Emptiness _emptiness = Emptiness::Unintended; ///< Whether to have no instructions.
    Completeness _completeness = Completeness::Complete; ///< Whether all code is there.
    std::vector<uint32_t> _brTableLabels;                ///< See wasm::Function::brTableLabels.
    std::vector<wasm::ValueType> _selectTypes;           ///< See wasm::Function::selectTypes.
    std::vector<wasm::CatchClause>
        _catchClauses; ///< See wasm::Function::catchClauses; tags are no indices yet.
};

} // namespace endo::codegen
