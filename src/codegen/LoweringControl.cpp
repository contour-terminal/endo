// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <array>
#include <cstdint>
#include <expected>
#include <span>
#include <utility>
#include <variant>

#include <codegen/Linking.hpp>
#include <codegen/Lowering.hpp>

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

namespace
{
    // ---- Locals and top-level values

    Lowered lowerLocal(Lowering& lowering, Expr const& /*expr*/, LocalExpr const& local)
    {
        lowering.storageOf(local.local).read(lowering.code());
        return {};
    }

    Lowered lowerTopLevel(Lowering& lowering, Expr const& expr, TopLevelExpr const& topLevel)
    {
        auto& module = lowering.module();
        auto const id = topLevel.target.binding;
        if (std::holds_alternative<Function>(module.tree().binding(id).definition))
            return pushFunctionValue(lowering, topLevel.target, {}, expr);
        return representationOf(module, expr.type).transform([&](Representation const& wanted) {
            auto const& storage = module.value(id);
            storage.read(lowering.code());
            changeRepresentation(module, lowering.code(), storage.representation(), wanted);
        });
    }

    /// Sets @p storage to the value of the only child of @p expr.
    Lowered writeChild(Lowering& lowering, Expr const& expr, LocalStorage const& storage)
    {
        return storage.write(lowering.code(), [&] {
            return lowering.lowerAs(expr.children.front(), storage.representation());
        });
    }

    Lowered lowerLet(Lowering& lowering, Expr const& expr, LetExpr const& let)
    {
        auto const type = lowering.expr(expr.children.front()).type;
        return representationOf(lowering.module(), type).and_then([&](Representation const& representation) {
            return writeChild(lowering, expr, lowering.declareLocal(let.local, let.name, representation));
        });
    }

    Lowered lowerInitTopLevel(Lowering& lowering, Expr const& expr, InitTopLevelExpr const& init)
    {
        auto& module = lowering.module();
        return writeChild(lowering, expr, module.value(init.binding)).transform([&] {
            // Whoever runs a session has to know which of its definitions count, also if it fails later.
            if (module.tree().sessionName().empty())
                return;
            lowering.code().constI32(static_cast<int32_t>(std::to_underlying(init.binding)));
            lowering.call(module.hostFunction("defined", { .params = { wasm::I32 }, .results = {} }));
        });
    }

    Lowered lowerAssign(Lowering& lowering, Expr const& expr, AssignExpr const& assign)
    {
        using Storage = std::expected<LocalStorage, CompileError>;
        return std::visit(
                   core::Overloaded {
                       [&](LocalRef const& target) -> Storage { return lowering.storageOf(target.local); },
                       [&](TopLevelRef const& target) -> Storage {
                           return lowering.module().value(target.binding);
                       },
                       [&](ImportRef const& target) -> Storage {
                           return importValue(lowering.module(), target);
                       },
                   },
                   assign.target)
            .and_then([&](LocalStorage const& storage) { return writeChild(lowering, expr, storage); });
    }

    // ---- Branches

    Lowered lowerIf(Lowering& lowering, Expr const& expr, IfExpr const& /*kind*/)
    {
        return representationOf(lowering.module(), expr.type).and_then([&](Representation const& result) {
            return lowering.lower(expr.children[0]).and_then([&] {
                return lowering.code().ifElse(
                    shapeOf(result),
                    [&] { return lowering.lower(expr.children[1]); },
                    [&] { return lowering.lower(expr.children[2]); });
            });
        });
    }

    // ---- Leaving

    Lowered lowerBreak(Lowering& lowering, Expr const& /*expr*/, BreakExpr const& /*kind*/)
    {
        lowering.exits().jumpTo(lowering.innermostLoop().end);
        return {};
    }

    Lowered lowerContinue(Lowering& lowering, Expr const& /*expr*/, ContinueExpr const& /*kind*/)
    {
        lowering.exits().jumpTo(lowering.innermostLoop().next);
        return {};
    }

    Lowered lowerUnreachable(Lowering& lowering, Expr const& expr, UnreachableExpr const& /*kind*/)
    {
        // Both ends leave the code after it unreachable, which needs no value on the stack.
        if (auto const mark = lowering.openMark(expr, MarkKind::Unreachable))
            lowering.fail(*mark);
        else
            lowering.code().emit(Unreachable);
        return {};
    }

    constexpr auto Rules = std::array {
        rule<LocalExpr, lowerLocal>(),
        rule<TopLevelExpr, lowerTopLevel>(),
        rule<LetExpr, lowerLet>(),
        rule<InitTopLevelExpr, lowerInitTopLevel>(),
        rule<AssignExpr, lowerAssign>(),
        rule<IfExpr, lowerIf>(),
        rule<BreakExpr, lowerBreak>(),
        rule<ContinueExpr, lowerContinue>(),
        rule<UnreachableExpr, lowerUnreachable>(),
    };
} // namespace

std::span<LoweringRule const> controlRules() noexcept
{
    return Rules;
}

} // namespace endo::codegen
