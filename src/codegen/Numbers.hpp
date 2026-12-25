// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>
#include <utility>

#include <codegen/FunctionBuilder.hpp>
#include <codegen/Lowering.hpp>
#include <typedtree/Tree.hpp>

/// @file Numbers.hpp
/// How generated code computes with each number type of the tree.

namespace endo::codegen
{

/// What generated code computes a number type with. Integers of at most 32 bits are kept as `i32`, extended
/// by their sign or by zeros.
enum class Machine : uint8_t
{
    SmallSigned,   ///< Signed, at most 32 bits.
    SmallUnsigned, ///< Unsigned, at most 32 bits; also `bool`.
    I64,           ///< Signed, 64 bits.
    U64,           ///< Unsigned, 64 bits.
    F32,           ///< Floating point, 32 bits.
    F64,           ///< Floating point, 64 bits.
};

/// How many there are.
inline constexpr auto MachineCount = std::size_t { std::to_underlying(Machine::F64) } + 1;

/// The instructions of one Machine.
struct MachineInfo
{
    wasm::ValueType value {};                  ///< The WebAssembly type.
    std::array<wasm::Opcode, 6> comparison {}; ///< By CompareOp.
    /// By ArithOp, as far as there is an instruction. Of integers it ignores that a result may not fit.
    std::array<std::optional<wasm::Opcode>, 6> arithmetic {};
    std::optional<wasm::Opcode> shiftLeft;  ///< Of integers; ignores that bits may leave the type.
    std::optional<wasm::Opcode> shiftRight; ///< Of integers; keeps the sign of a signed one.
};

/// @param machine What computes a number type.
/// @return Its instructions.
[[nodiscard]] MachineInfo const& machineInfo(Machine machine);

/// A number type of a fixed size, or `bool`.
struct Number
{
    std::string_view name; ///< Its name.
    Machine machine;       ///< What computes it.
    uint8_t bits;          ///< How many bits it has; 0 for `bool`.
    int64_t least;         ///< The smallest value of an integer type.
    uint64_t most;         ///< The largest value of an integer type.

    /// @return The instructions that compute it.
    [[nodiscard]] MachineInfo const& info() const { return machineInfo(machine); }

    /// @return Whether it is `f32` or `f64`.
    [[nodiscard]] bool isFloat() const { return machine == Machine::F32 || machine == Machine::F64; }

    /// @return Whether it has at most 32 bits and is no float.
    [[nodiscard]] bool isSmall() const
    {
        return machine == Machine::SmallSigned || machine == Machine::SmallUnsigned;
    }

    /// @return Whether it has 64 bits.
    [[nodiscard]] bool isWide() const { return bits == 64; }

    /// @return Whether it is an integer, which `bool` is not.
    [[nodiscard]] bool isInteger() const { return !isFloat() && bits != 0; }

    /// @return Whether it is a signed integer.
    [[nodiscard]] bool isSigned() const { return machine == Machine::SmallSigned || machine == Machine::I64; }
};

/// The number that a type of the tree is.
/// @param lowering The function under construction.
/// @param type The type.
/// @return The number; or nothing if it is none of a fixed size.
[[nodiscard]] std::optional<Number> numberOf(Lowering& lowering, typedtree::TypeId type);

/// The number type of an operation of the tree.
/// @param lowering The function under construction.
/// @param type The type of its operands.
/// @return The type; or the error that it is not supported yet.
[[nodiscard]] std::expected<Number, CompileError> requireNumber(Lowering& lowering, typedtree::TypeId type);

/// The integer type of an operation of the tree.
/// @param lowering The function under construction.
/// @param type The type of its operands.
/// @return The type; or the error that it is not supported yet.
[[nodiscard]] std::expected<Number, CompileError> requireInteger(Lowering& lowering, typedtree::TypeId type);

/// Pushes an integer.
/// @param code The function under construction.
/// @param number Its type.
/// @param value The integer; of `u64`, the one with the same bits.
void pushInteger(FunctionBuilder& code, Number const& number, int64_t value);

/// The bits of a literal as it stands on the stack.
/// @param number Its type.
/// @param kind Any expression of that type.
/// @return The bits, in the lower half if the value has 32 bits; nothing if it is no literal.
[[nodiscard]] std::optional<uint64_t> literalBits(Number const& number, typedtree::ExprKind const& kind);

/// Compares the two values on the stack.
/// @param code The function under construction.
/// @param number Their type.
/// @param op How to compare them.
void emitComparison(FunctionBuilder& code, Number const& number, typedtree::CompareOp op);

/// Computes with the two numbers on the stack.
/// @param lowering The function under construction.
/// @param expr The node, which has the marks of the operation unless their checks are redirected.
/// @param number The type of both operands and the result.
/// @param op The operation.
void emitArithmetic(Lowering& lowering,
                    typedtree::Expr const& expr,
                    Number const& number,
                    typedtree::ArithOp op);

/// Checks that the float on the stack is a number, and leaves it there.
/// @param lowering The function under construction.
/// @param expr The node, which has the mark NotANumber.
/// @param number The type of the float.
void emitNumberCheck(Lowering& lowering, typedtree::Expr const& expr, Number const& number);

/// Raises the integer below the top of the stack to the power of the one on top, in 64 bits.
///
/// Leaves what emitWideResult() takes. The lower bits are right also if the result does not fit.
/// @param lowering The function under construction.
/// @param expr The node, which has the mark NegativeExponent unless its check is redirected.
/// @param number The type of both.
/// @return I64 or U64: how the result is to be read.
[[nodiscard]] Machine emitWidePower(Lowering& lowering, typedtree::Expr const& expr, Number const& number);

/// Converts the number on the stack to another type.
/// @param lowering The function under construction.
/// @param expr The node, which has the mark Narrowing if the conversion can fail, or its check is redirected.
/// @param from The type of the number.
/// @param to The type it is to have.
void emitConvert(Lowering& lowering, typedtree::Expr const& expr, Number const& from, Number const& to);

/// Drops the bits of the integer on the stack that its type does not have.
/// @param code The function under construction.
/// @param number The type.
void emitTruncation(FunctionBuilder& code, Number const& number);

/// Converts the value on the stack, which has to fit.
/// @param code The function under construction.
/// @param from What computes its type.
/// @param to What computes the type it is to have.
void emitConversion(FunctionBuilder& code, Machine from, Machine to);

/// Turns the result of a function of the runtime module, computed in 64 bits, into an integer.
///
/// On the stack are the `i64`, and an `i32` that is not 0 if the exact result does not fit into 64 bits.
/// @param lowering The function under construction.
/// @param expr The node.
/// @param kind The kind of its mark that fails if the result does not fit into @p number.
/// @param wide I64 or U64: how the result is to be read.
/// @param number The integer type; `u64` exactly if @p wide is U64.
void emitWideResult(Lowering& lowering,
                    typedtree::Expr const& expr,
                    typedtree::MarkKind kind,
                    Machine wide,
                    Number const& number);

} // namespace endo::codegen
