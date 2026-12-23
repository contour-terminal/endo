// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Lowering.hpp>
#include <codegen/Numbers.hpp>

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

namespace
{
    /// The length of a literal in bytes.
    uint32_t lengthOf(std::string const& literal)
    {
        return static_cast<uint32_t>(literal.size());
    }

    Lowered lowerString(Lowering& lowering, Expr const& /*expr*/, StringExpr const& literal)
    {
        pushLiteral(lowering, literal.value);
        return {};
    }

    // ---- concat

    /// A part of a string being built: a literal, whose bytes come from its data segment, or a string.
    using StringPart = std::variant<std::string const*, Temporary>;

    /// Evaluates the parts of nested calls of `concat`, from left to right, and adds them to @p parts.
    /// @param lowering The function under construction.
    /// @param id A call of `concat` or one of its arguments.
    /// @param parts The parts so far.
    Lowered lowerParts(Lowering& lowering, ExprId id, std::vector<StringPart>& parts)
    {
        auto const& expr = lowering.expr(id);
        if (auto const* const literal = std::get_if<StringExpr>(&expr.kind))
        {
            if (!literal->value.empty())
                parts.emplace_back(&literal->value);
            return {};
        }
        auto const* const call = std::get_if<CallDirectExpr>(&expr.kind);
        if (call != nullptr && call->target == Target { BuiltinRef { "concat" } })
        {
            for (auto const child: expr.children)
                if (auto lowered = lowerParts(lowering, child, parts); !lowered)
                    return lowered;
            return {};
        }
        return lowering.lower(id).transform([&] {
            auto part = lowering.code().temporary(refTo(lowering.module().runtimeType("string")));
            lowering.code().emit(LocalSet, part);
            parts.emplace_back(std::move(part));
        });
    }

    /// Pushes the length of @p part, an `i32`.
    void pushLength(FunctionBuilder& code, StringPart const& part)
    {
        if (auto const* const literal = std::get_if<std::string const*>(&part))
        {
            code.constI32(static_cast<int32_t>(lengthOf(**literal)));
            return;
        }
        code.emit(LocalGet, std::get<Temporary>(part));
        code.emit(ArrayLen);
    }

    /// Lowers a call of `concat` with all that are its arguments: one string is built, and the ones in
    /// between are not, which the tree's document allows.
    Lowered lowerConcat(Lowering& lowering, Expr const& expr)
    {
        auto parts = std::vector<StringPart> {};
        for (auto const child: expr.children)
            if (auto lowered = lowerParts(lowering, child, parts); !lowered)
                return lowered;

        auto& code = lowering.code();
        auto const type = lowering.module().runtimeType("string");
        // In 64 bits, as one long string can be many parts.
        code.constI64(0);
        for (auto const& part: parts)
        {
            pushLength(code, part);
            code.emit(I64ExtendI32U);
            code.emit(I64Add);
        }
        lowering.call(lowering.module().runtimeFunction("new_string"));

        auto const whole = code.temporary(refTo(type));
        auto const position = code.temporary(wasm::I32);
        code.emit(LocalSet, whole);
        code.constI32(0);
        code.emit(LocalSet, position);
        for (auto const& part: parts)
        {
            code.emit(LocalGet, whole);
            code.emit(LocalGet, position);
            if (auto const* const text = std::get_if<Temporary>(&part))
                code.emit(LocalGet, *text);
            code.constI32(0);
            pushLength(code, part);
            if (auto const* const literal = std::get_if<std::string const*>(&part))
                code.emit(ArrayInitData, type, lowering.module().literalData(**literal));
            else
                code.emit(ArrayCopy, type, type);
            if (&part == &parts.back())
                break;
            code.emit(LocalGet, position);
            pushLength(code, part);
            code.emit(I32Add);
            code.emit(LocalSet, position);
        }
        code.emit(LocalGet, whole);
        return {};
    }

    Lowered lowerByteLength(Lowering& lowering, Expr const& expr)
    {
        return lowering.lowerAll(expr.children).transform([&] {
            lowering.code().emit(ArrayLen);
            lowering.code().emit(I64ExtendI32U);
        });
    }

    constexpr auto BuiltinRules = std::to_array<BuiltinRule>({
        { .name = "byte_length", .lower = lowerByteLength },
        { .name = "concat", .lower = lowerConcat },
    });

    constexpr auto Rules = std::array {
        rule<StringExpr, lowerString>(),
    };
} // namespace

void emitKeptLiteral(Lowering& lowering,
                     std::string_view runtimeType,
                     std::string const& text,
                     std::function<void()> const& pushNew)
{
    auto& code = lowering.code();
    auto const type = lowering.module().runtimeType(runtimeType);
    auto const global = lowering.module().literalGlobal(runtimeType, text);
    code.block(refTo(type), [&](Label done) {
        code.emit(GlobalGet, global);
        code.emit(BrOnNonNull, done);
        auto const value = code.temporary(refTo(type));
        pushNew();
        code.emit(LocalTee, value);
        code.emit(GlobalSet, global);
        code.emit(LocalGet, value);
    });
}

void pushLiteral(Lowering& lowering, std::string const& literal)
{
    emitKeptLiteral(lowering, "string", literal, [&] {
        auto& code = lowering.code();
        auto& module = lowering.module();
        code.constI32(0);
        code.constI32(static_cast<int32_t>(lengthOf(literal)));
        code.emit(ArrayNewData, module.runtimeType("string"), module.literalData(literal));
    });
}

void emitStringComparison(Lowering& lowering, CompareOp op)
{
    auto& code = lowering.code();
    if (op == CompareOp::Eq || op == CompareOp::Ne)
    {
        lowering.call(lowering.module().runtimeFunction("equal_strings"));
        if (op == CompareOp::Ne)
            code.emit(I32Eqz);
        return;
    }
    // Less, equal or greater is told by a number below, equal to or above 0.
    lowering.call(lowering.module().runtimeFunction("compare_strings"));
    code.constI32(0);
    code.emit(machineInfo(Machine::SmallSigned).comparison.at(std::to_underlying(op)));
}

std::span<LoweringRule const> stringRules() noexcept
{
    return Rules;
}

std::span<BuiltinRule const> stringBuiltins() noexcept
{
    return BuiltinRules;
}

} // namespace endo::codegen
