// SPDX-License-Identifier: Apache-2.0
#include <array>

#include <codegen/Lowering.hpp>

namespace endo::codegen
{

using namespace typedtree;

namespace
{
    Lowered lowerLocal(Lowering& lowering, Expr const& /*expr*/, LocalExpr const& local)
    {
        lowering.storageOf(local.local).read(lowering.code());
        return {};
    }

    Lowered lowerUnreachable(Lowering& lowering, Expr const& expr, UnreachableExpr const& /*kind*/)
    {
        // Both ends leave the code after it unreachable, which needs no value on the stack.
        if (auto const mark = lowering.openMark(expr, MarkKind::Unreachable))
            lowering.fail(*mark);
        else
            lowering.code().emit(wasm::Opcode::Unreachable);
        return {};
    }

    constexpr auto Rules = std::array {
        rule<LocalExpr, lowerLocal>(),
        rule<UnreachableExpr, lowerUnreachable>(),
    };
} // namespace

std::span<LoweringRule const> controlRules() noexcept
{
    return Rules;
}

} // namespace endo::codegen
