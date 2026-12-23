// SPDX-License-Identifier: Apache-2.0
#include <limits>
#include <utility>
#include <variant>

#include <codegen/Numbers.hpp>

namespace endo::codegen
{

using namespace typedtree;
using wasm::Opcode;

namespace
{
    static_assert(std::to_underlying(CompareOp::Ge) + 1 == 6 && std::to_underlying(ArithOp::Pow) + 1 == 6);

    using enum Opcode;

    /// Where a table has no instruction.
    constexpr auto None = std::optional<Opcode> {};

    /// By Machine.
    constexpr auto Machines = std::array<MachineInfo, MachineCount> { {
        { .value = wasm::I32,
          .comparison = { I32Eq, I32Ne, I32LtS, I32LeS, I32GtS, I32GeS },
          .arithmetic = { I32Add, I32Sub, I32Mul, I32DivS, I32RemS, None },
          .shiftLeft = I32Shl,
          .shiftRight = I32ShrS },
        { .value = wasm::I32,
          .comparison = { I32Eq, I32Ne, I32LtU, I32LeU, I32GtU, I32GeU },
          .arithmetic = { I32Add, I32Sub, I32Mul, I32DivU, I32RemU, None },
          .shiftLeft = I32Shl,
          .shiftRight = I32ShrU },
        { .value = wasm::I64,
          .comparison = { I64Eq, I64Ne, I64LtS, I64LeS, I64GtS, I64GeS },
          .arithmetic = { I64Add, I64Sub, I64Mul, I64DivS, I64RemS, None },
          .shiftLeft = I64Shl,
          .shiftRight = I64ShrS },
        { .value = wasm::I64,
          .comparison = { I64Eq, I64Ne, I64LtU, I64LeU, I64GtU, I64GeU },
          .arithmetic = { I64Add, I64Sub, I64Mul, I64DivU, I64RemU, None },
          .shiftLeft = I64Shl,
          .shiftRight = I64ShrU },
        { .value = wasm::F32,
          .comparison = { F32Eq, F32Ne, F32Lt, F32Le, F32Gt, F32Ge },
          .arithmetic = { F32Add, F32Sub, F32Mul, F32Div, None, None } },
        { .value = wasm::F64,
          .comparison = { F64Eq, F64Ne, F64Lt, F64Le, F64Gt, F64Ge },
          .arithmetic = { F64Add, F64Sub, F64Mul, F64Div, None, None } },
    } };
} // namespace

MachineInfo const& machineInfo(Machine machine)
{
    return Machines.at(std::to_underlying(machine));
}

std::optional<Number> numberOf(Lowering& lowering, TypeId type)
{
    auto const* const primitive = std::get_if<PrimitiveType>(&lowering.module().tree().types()[type]);
    if (primitive == nullptr)
        return std::nullopt;
    auto const& info = primitiveInfo(primitive->primitive);
    auto const isWide = info.bits == 64;
    auto const unusedBits = 64U - info.bits;
    auto number = Number { .name = info.name, .machine = {}, .bits = info.bits, .least = 0, .most = 0 };
    switch (info.numberClass)
    {
        case NumberClass::Signed:
            number.machine = isWide ? Machine::I64 : Machine::SmallSigned;
            number.most = std::numeric_limits<uint64_t>::max() >> (unusedBits + 1);
            number.least = -static_cast<int64_t>(number.most) - 1;
            return number;
        case NumberClass::Unsigned:
            number.machine = isWide ? Machine::U64 : Machine::SmallUnsigned;
            number.most = std::numeric_limits<uint64_t>::max() >> unusedBits;
            return number;
        case NumberClass::Float: number.machine = isWide ? Machine::F64 : Machine::F32; return number;
        case NumberClass::BigInt: return std::nullopt;
        case NumberClass::None: break;
    }
    if (primitive->primitive != Primitive::Bool)
        return std::nullopt;
    number.machine = Machine::SmallUnsigned;
    number.most = 1;
    return number;
}

std::expected<Number, CompileError> requireNumber(Lowering& lowering, TypeId type)
{
    // Gives the error for a type without a representation.
    return representationOf(lowering.module(), type).transform([&](Representation const&) {
        auto const number = numberOf(lowering, type);
        if (!number)
            throw BuilderMisuse { "an operation on numbers has another type" };
        return *number;
    });
}

std::expected<Number, CompileError> requireInteger(Lowering& lowering, TypeId type)
{
    return requireNumber(lowering, type).transform([](Number const& number) {
        if (!number.isInteger())
            throw BuilderMisuse { "an operation on integers has another type" };
        return number;
    });
}

void pushInteger(FunctionBuilder& code, Number const& number, int64_t value)
{
    if (number.isSmall())
        code.constI32(static_cast<int32_t>(value));
    else
        code.constI64(value);
}

void emitComparison(FunctionBuilder& code, Number const& number, CompareOp op)
{
    code.emit(number.info().comparison.at(std::to_underlying(op)));
}

} // namespace endo::codegen
