// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <span>
#include <utility>
#include <variant>
#include <vector>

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
            if (module.tree().sessionName().empty())
                storage.read(lowering.code());
            else
                readKept(lowering, storage);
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

    /// @return Whether a check can fail while an expression is computed. Of a call of a function of a
    /// program, that is
    ///         not known.
    [[nodiscard]] bool canFail(ModuleContext const& module, ExprId root)
    {
        auto const& tree = module.tree();
        auto const isOfProgram = [](Target const& target) {
            return std::holds_alternative<TopLevelRef>(target) || std::holds_alternative<ImportRef>(target);
        };
        auto pending = std::vector { root };
        while (!pending.empty())
        {
            auto const& expr = tree.expr(pending.back());
            pending.pop_back();
            if (std::ranges::any_of(expr.marks, [&](MarkId mark) {
                    return isComputed(tree.mark(mark).kind) && !module.isProven(mark);
                }))
                return true;
            if (std::holds_alternative<CallIndirectExpr>(expr.kind))
                return true;
            // A function that is given to a built-in one can be called there.
            if (auto const* const call = std::get_if<CallDirectExpr>(&expr.kind);
                call != nullptr && isOfProgram(call->target))
                return true;
            if (auto const* const partial = std::get_if<PartialExpr>(&expr.kind);
                partial != nullptr && isOfProgram(partial->target))
                return true;
            if (auto const* const name = std::get_if<TopLevelExpr>(&expr.kind);
                name != nullptr && std::holds_alternative<FunctionType>(tree.types()[expr.type]))
                return true;
            pending.append_range(expr.children);
            for (auto const& arm: armsOf(expr))
            {
                if (arm.guard)
                    pending.push_back(*arm.guard);
                pending.push_back(arm.body);
            }
        }
        return false;
    }

    Lowered lowerIf(Lowering& lowering, Expr const& expr, IfExpr const& /*kind*/)
    {
        // The condition of a clause has no effects, so it is not computed if it is proven to hold. But that
        // is only proven for a program that gets there: what follows can rely on the checks in the condition
        // as well.
        auto const& otherwise = lowering.module().tree().expr(expr.children[2]);
        if (std::holds_alternative<UnreachableExpr>(otherwise.kind))
            if (auto const kind = lowering.module().tree().mark(otherwise.marks.front()).kind;
                isOfClause(kind) && !lowering.openMark(otherwise, kind)
                && !canFail(lowering.module(), expr.children[0]))
                return lowering.lower(expr.children[1]);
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
        if (auto const mark = lowering.openMark(expr, lowering.module().tree().mark(expr.marks.front()).kind))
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

void readKept(Lowering& lowering, LocalStorage const& storage)
{
    auto& code = lowering.code();
    auto const& type = storage.representation().value;
    auto const global = storage.global();
    auto& module = lowering.module();
    auto const fail = [&] {
        lowering.call(module.runtimeFunction("value_released"));
        code.emit(Unreachable);
    };
    if (global && storage.representation().layout == Layout::Counted)
    {
        storage.readIsSet(code);
        code.emit(I32Eqz);
        code.ifThen(fail);
        storage.read(code);
        return;
    }
    // A number holds no memory, so it is never released.
    if (!global || type.kind != wasm::ValueKind::Ref)
    {
        storage.read(code);
        return;
    }
    if (type.nullable == wasm::Nullable::Yes)
    {
        // Null is the empty list, so there is an object that stands for a released value.
        code.emit(GlobalGet, *global);
        code.emit(GlobalGet, module.runtimeGlobal("released"));
        code.emit(RefEq);
        code.ifThen(fail);
        code.emit(GlobalGet, *global);
        return;
    }
    code.block(type, [&](Label found) {
        code.emit(GlobalGet, *global);
        code.emit(BrOnNonNull, found);
        fail();
    });
}

std::span<LoweringRule const> controlRules() noexcept
{
    return Rules;
}

} // namespace endo::codegen
