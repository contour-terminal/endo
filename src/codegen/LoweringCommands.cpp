// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <cstdint>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Lowering.hpp>
#include <codegen/Objects.hpp>
#include <codegen/Representation.hpp>

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

namespace
{
    /// The functions that say of their argument that it was computed, and the form it then has.
    constexpr auto MarkingFunctions = std::to_array<std::pair<std::string_view, ArgumentForm>>({
        { "Command.data", ArgumentForm::Data },
        { "Command.dataWords", ArgumentForm::DataTexts },
    });

    /// What an expression among the arguments gives.
    ArgumentForm formOf(Lowering& lowering, CommandArgument const& argument)
    {
        if (argument.pattern)
            return ArgumentForm::Pattern;
        if (auto const* const call = std::get_if<CallDirectExpr>(&lowering.expr(argument.value).kind))
            if (auto const* const builtin = std::get_if<BuiltinRef>(&call->target))
                for (auto const& [name, form]: MarkingFunctions)
                    if (builtin->name == name)
                        return form;
        auto const type = lowering.expr(argument.value).type;
        return std::holds_alternative<ListType>(lowering.module().tree().types()[type]) ? ArgumentForm::Texts
                                                                                        : ArgumentForm::Text;
    }

    /// What is constant in @p command.
    CommandDescription describe(Lowering& lowering, CommandExpr const& command)
    {
        auto const describeStage = [&](CommandStage const& stage) {
            auto description = StageDescription {};
            if (auto const* const builtin = std::get_if<BuiltinCommand>(&stage.runs))
                description.builtin = builtin->name;
            for (auto const& argument: stage.arguments)
                description.arguments.push_back(formOf(lowering, argument));
            for (auto const& redirect: stage.redirects)
                description.redirects.push_back(redirect.kind);
            return description;
        };
        return {
            .mode = command.mode,
            .placement = command.placement,
            .variables = command.variables | std::views::transform(&CommandVariable::name)
                         | std::ranges::to<std::vector>(),
            .input = command.input ? InputSource::Operand : InputSource::Inherited,
            .stages = command.stages | std::views::transform(describeStage) | std::ranges::to<std::vector>(),
        };
    }

    /// Pushes a new array with the values of the operands, evaluated in their order.
    Lowered pushOperands(Lowering& lowering, std::span<ExprId const> operands)
    {
        auto& code = lowering.code();
        auto const type = lowering.module().runtimeType("arguments");
        auto const array = code.temporary(refTo(type));
        code.constI32(static_cast<int32_t>(operands.size()));
        code.emit(ArrayNewDefault, type);
        code.emit(LocalSet, array);
        for (auto const& [index, operand]: std::views::enumerate(operands))
        {
            code.emit(LocalGet, array);
            code.constI32(static_cast<int32_t>(index));
            if (auto lowered = lowering.lowerAs(operand, GenericRepresentation); !lowered)
                return lowered;
            code.emit(ArraySet, type);
        }
        code.emit(LocalGet, array);
        return {};
    }

    /// Builds an object.
    /// @param form What it is.
    /// @param pushField Pushes the value of the field at a position, as the layout of @p form says.
    template <typename PushField>
    Lowered pushObject(Lowering& lowering, ObjectForm const& form, PushField const& pushField)
    {
        return lowering.module().objects().descriptor(form).and_then([&](GlobalRef descriptor) -> Lowered {
            lowering.code().emit(GlobalGet, descriptor);
            for (auto const position:
                 std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(form.layout.fields.size())))
                if (auto pushed = pushField(position); !pushed)
                    return pushed;
            lowering.code().emit(StructNew, form.layout.type);
            return {};
        });
    }

    Lowered lowerCommand(Lowering& lowering, Expr const& expr, CommandExpr const& command)
    {
        auto& module = lowering.module();
        auto& code = lowering.code();
        auto const number = module.addCommand(describe(lowering, command));
        code.emit(GlobalGet, module.moduleNumber());
        code.constI32(static_cast<int32_t>(number));
        if (auto pushed = pushOperands(lowering, operandsOf(command)); !pushed)
            return pushed;
        lowering.call(module.runtimeFunction("run_command"));

        auto const hasFailed = code.temporary(wasm::I32);
        auto const exitCode = code.temporary(wasm::I64);
        auto const text = code.temporary(refTo(module.runtimeType("string")));
        code.emit(LocalSet, text);
        code.emit(LocalSet, exitCode);
        code.emit(LocalSet, hasFailed);

        auto const forms = formsOf(module, expr.type);
        auto const& ok = forms.at(0);
        auto const& error = forms.at(1);
        auto const errorType = std::get<ResultType>(module.tree().types()[expr.type]).error;
        auto const record = formsOf(module, errorType).front();

        auto const pushRecordField = [&](uint32_t position) -> Lowered {
            auto const isCode = position == record.positionOf("code");
            code.emit(LocalGet, isCode ? exitCode.local() : text.local());
            return {};
        };
        auto const pushError = [&] {
            return pushObject(
                lowering, error, [&](uint32_t) { return pushObject(lowering, record, pushRecordField); });
        };
        auto const pushOk = [&] {
            return pushObject(lowering, ok, [&](uint32_t) -> Lowered {
                if (command.mode == CommandMode::Capture)
                    code.emit(LocalGet, text);
                else
                    code.emit(GlobalGet, module.runtimeGlobal("unit"));
                return {};
            });
        };
        return representationOf(module, expr.type).and_then([&](Representation const& result) {
            code.emit(LocalGet, hasFailed);
            return code.ifElse(shapeOf(result), pushError, pushOk);
        });
    }

    constexpr auto Rules = std::array {
        rule<CommandExpr, lowerCommand>(),
    };
} // namespace

std::span<LoweringRule const> commandRules() noexcept
{
    return Rules;
}

} // namespace endo::codegen
