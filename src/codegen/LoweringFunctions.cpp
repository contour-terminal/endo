// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <ranges>
#include <variant>
#include <vector>

#include <codegen/Builtins.hpp>
#include <codegen/Lowering.hpp>

namespace endo::codegen
{

using namespace typedtree;

namespace
{
    /// Writes a call, whose arguments are the children of @p expr.
    /// @param lowering The function under construction.
    /// @param expr The call.
    /// @param position Whether it is a tail call.
    /// @param target What is called.
    /// @param pushExtraArguments Pushes what the function takes after them.
    Lowered lowerCall(Lowering& lowering,
                      Expr const& expr,
                      CallPosition position,
                      CallTarget const& target,
                      PlainBody auto const& pushExtraArguments)
    {
        for (auto const& [argument, parameter]: std::views::zip(expr.children, target.parameters))
            if (auto lowered = lowering.lowerAs(argument, parameter); !lowered)
                return lowered;
        pushExtraArguments();
        return representationOf(lowering.module(), expr.type).transform([&](Representation const& wanted) {
            // WebAssembly demands that both functions return the same type. Any other tail call uses stack,
            // until functions can return their result in generic form ("Result form" in the plan).
            auto const returnsSame = target.result == wanted && target.result == lowering.result();
            if (position == CallPosition::Tail && returnsSame)
            {
                lowering.code().emit(wasm::Opcode::ReturnCall, target.function);
                return;
            }
            lowering.code().emit(wasm::Opcode::Call, target.function);
            changeRepresentation(lowering.module(), lowering.code(), target.result, wanted);
        });
    }

    /// How a built-in with the declaration @p used, implemented by @p function, is called.
    std::expected<CallTarget, CompileError> targetOf(ModuleContext& module,
                                                     UsedFunction const& used,
                                                     FunctionRef function)
    {
        auto target = CallTarget { .function = function, .parameters = {}, .result = {} };
        auto type = used.type;
        for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, used.arity))
        {
            auto const& curried = std::get<FunctionType>(module.tree().types()[type]);
            auto parameter = representationOf(module, curried.parameter);
            if (!parameter)
                return std::unexpected { std::move(parameter).error() };
            target.parameters.push_back(*parameter);
            type = curried.result;
        }
        return representationOf(module, type).transform([&](Representation const& result) {
            target.result = result;
            return std::move(target);
        });
    }

    /// The function that implements a built-in.
    FunctionRef implementationOf(ModuleContext& module, Builtin const& builtin)
    {
        if (builtin.home == BuiltinHome::RuntimeModule)
            return module.runtimeFunction(builtin.import);
        throw BuilderMisuse { "a built-in is implemented nowhere" };
    }

    Lowered lowerBuiltinCall(Lowering& lowering,
                             Expr const& expr,
                             CallPosition position,
                             BuiltinRef const& reference)
    {
        auto& module = lowering.module();
        auto const* const builtin = findBuiltin(reference.name);
        if (builtin == nullptr)
            return notSupported(std::format("the built-in '{}'", reference.name));
        auto const* const used = module.tree().findUsedFunction(reference);
        if (used == nullptr || !std::ranges::equal(used->marks, builtin->marks))
            throw BuilderMisuse { std::format("the built-in '{}' has other marks than expected",
                                              reference.name) };

        return targetOf(module, *used, implementationOf(module, *builtin))
            .and_then([&](CallTarget const& target) {
                return lowerCall(lowering, expr, position, target, [&] {
                    if (builtin->marks.empty())
                        return;
                    lowering.code().emit(wasm::Opcode::GlobalGet, module.moduleNumber());
                    for (auto const kind: builtin->marks)
                    {
                        auto const mark = lowering.openMark(expr, kind);
                        lowering.code().constI32(mark ? static_cast<int32_t>(std::to_underlying(*mark))
                                                      : ProvenMark);
                    }
                });
            });
    }

    Lowered lowerCallDirect(Lowering& lowering, Expr const& expr, CallDirectExpr const& call)
    {
        return std::visit(
            core::Overloaded {
                [&](TopLevelRef const& target) {
                    return lowerCall(
                        lowering, expr, call.position, lowering.module().function(target.binding), [] {});
                },
                [&](ImportRef const&) { return Lowered { notSupported("calls of imported functions") }; },
                [&](BuiltinRef const& target) {
                    return lowerBuiltinCall(lowering, expr, call.position, target);
                },
            },
            call.target);
    }

    constexpr auto Rules = std::array {
        rule<CallDirectExpr, lowerCallDirect>(),
    };
} // namespace

std::span<LoweringRule const> functionRules() noexcept
{
    return Rules;
}

} // namespace endo::codegen
