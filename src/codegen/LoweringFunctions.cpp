// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Builtins.hpp>
#include <codegen/FunctionValues.hpp>
#include <codegen/Linking.hpp>
#include <codegen/Lowering.hpp>
#include <codegen/Sequences.hpp>

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

namespace
{
    /// Writes a call, whose arguments are the children of @p expr.
    /// @param lowering The function under construction.
    /// @param expr The call.
    /// @param position Whether it is a tail call.
    /// @param target What is called.
    Lowered lowerCall(Lowering& lowering, Expr const& expr, CallPosition position, CallTarget const& target)
    {
        for (auto const& [argument, parameter]: std::views::zip(expr.children, target.parameters))
            if (auto lowered = lowering.lowerAs(argument, parameter); !lowered)
                return lowered;
        return representationOf(lowering.module(), expr.type).transform([&](Representation const& wanted) {
            // WebAssembly demands that both functions return the same type. What functionsWithGenericResult()
            // leaves is a function with a generic result that calls one without: that one makes no tail call
            // that could come back here, so the stack does not grow with the number of calls.
            if (position == CallPosition::Tail && target.result == lowering.result())
            {
                lowering.call(target.function, CallPosition::Tail);
                return;
            }
            lowering.call(target.function);
            changeRepresentation(lowering.module(), lowering.code(), target.result, wanted);
        });
    }

    /// How a value goes to a host function: the type of that cannot name one of a module.
    wasm::ValueType passedToHost(Representation const& representation)
    {
        if (representation.layout != Layout::Object)
            return representation.value;
        return wasm::ValueType {
            .kind = wasm::ValueKind::Ref,
            .nullable = representation.value.nullable,
            .heap = { .kind = representation.runtimeType == "string" ? wasm::AbstractHeapType::Array
                                                                     : wasm::AbstractHeapType::Struct },
        };
    }

    /// Writes a call of a native function.
    /// @param lowering The function under construction.
    /// @param expr The call.
    /// @param name What the function is called.
    /// @param target What it takes and returns, without the function.
    Lowered lowerHostCall(Lowering& lowering,
                          Expr const& expr,
                          std::string_view name,
                          CallTarget const& target)
    {
        auto& module = lowering.module();
        auto& code = lowering.code();
        auto type = wasm::FuncType {};
        for (auto const& parameter: target.parameters)
            if (parameter.layout != Layout::Nothing)
                type.params.push_back(passedToHost(parameter));
        auto const isObject = target.result.layout == Layout::Object;
        // A string, or the description of an object.
        if (isObject)
            type.results.push_back({ .kind = wasm::ValueKind::Ref,
                                     .nullable = wasm::Nullable::No,
                                     .heap = { .kind = wasm::AbstractHeapType::Array } });
        else if (target.result.layout == Layout::Unboxed)
            type.results.push_back(target.result.value);

        for (auto const& [argument, parameter]: std::views::zip(expr.children, target.parameters))
            if (auto lowered = lowering.lowerAs(argument, parameter); !lowered)
                return lowered;
        lowering.call(module.hostFunction(name, type));
        if (!isObject)
            return {};
        if (target.result.runtimeType == "string")
        {
            code.emit(RefCast, target.result.value);
            return representationOf(module, expr.type).transform([&](Representation const& wanted) {
                changeRepresentation(module, code, target.result, wanted);
            });
        }
        lowering.call(module.runtimeFunction("decode"));
        changeRepresentation(module, code, GenericRepresentation, target.result);
        return {};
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

        if (builtin->home == BuiltinHome::InPlace)
            return builtinInPlace(builtin->name)(lowering, expr);
        if (builtin->home == BuiltinHome::Library)
            return importFunction(module, *builtin, *used, position).and_then([&](CallTarget const& target) {
                return lowerCall(lowering, expr, position, target);
            });
        return signatureOf(module, *used).and_then([&](CallTarget target) {
            if (builtin->home == BuiltinHome::Host)
                return lowerHostCall(lowering, expr, builtin->name, target);
            target.function = builtin->home == BuiltinHome::BuffersModule
                                  ? module.buffersFunction(builtin->import)
                                  : module.runtimeFunction(builtin->import);
            return lowerCall(lowering, expr, position, target);
        });
    }

    Lowered lowerCallDirect(Lowering& lowering, Expr const& expr, CallDirectExpr const& call)
    {
        return std::visit(core::Overloaded {
                              [&](TopLevelRef const& target) {
                                  return lowerCall(lowering,
                                                   expr,
                                                   call.position,
                                                   lowering.module().function(target.binding));
                              },
                              [&](ImportRef const& target) {
                                  return importFunction(lowering.module(), target, call.position)
                                      .and_then([&](CallTarget const& imported) {
                                          return lowerCall(lowering, expr, call.position, imported);
                                      });
                              },
                              [&](BuiltinRef const& target) {
                                  return lowerBuiltinCall(lowering, expr, call.position, target);
                              },
                          },
                          call.target);
    }

    // ---- Calls of function values

    /// Pushes the function that calls the function value in @p callee with @p count arguments, which it takes
    /// one by one: its generic entry if it has as many parameters, otherwise one of the runtime module that
    /// takes the same.
    void pushCode(Lowering& lowering, Local callee, std::size_t count)
    {
        auto& code = lowering.code();
        auto& module = lowering.module();
        auto const type = refTo(module.runtimeType(nameForArguments("code_", count)));
        code.block(type, [&](Label found) {
            code.emit(LocalGet, callee);
            code.emit(StructGet,
                      module.runtimeType("function"),
                      uint32_t { std::to_underlying(FunctionField::Code) });
            // The type of an entry tells the number of its parameters.
            code.emit(BrOnCast, found, wasm::NonNullFuncRef, type);
            code.emit(Drop);
            code.emit(RefFunc, module.runtimeFunction(nameForArguments("apply_", count)));
        });
    }

    Lowered lowerCallIndirect(Lowering& lowering, Expr const& expr, CallIndirectExpr const& call)
    {
        auto& module = lowering.module();
        auto& code = lowering.code();
        auto const arguments = std::span<ExprId const> { expr.children }.subspan(1);
        auto const wanted = representationOf(module, expr.type);
        if (!wanted)
            return std::unexpected { wanted.error() };
        if (auto lowered = lowering.lower(expr.children.front()); !lowered)
            return lowered;
        auto const callee = code.temporary(refTo(module.runtimeType("function")));
        code.emit(LocalTee, callee);
        for (auto const argument: arguments)
            if (auto lowered = lowering.lowerAs(argument, GenericRepresentation); !lowered)
                return lowered;

        // A function with a tail call of a function value returns its result in generic form itself.
        if (call.position == CallPosition::Tail && lowering.result() != GenericRepresentation)
            throw BuilderMisuse { "a tail call of a function value is in a function with another result" };
        auto const count = arguments.size();
        if (count > MostSeparateArguments)
        {
            code.emit(ArrayNewFixed, module.runtimeType("arguments"), static_cast<uint32_t>(count));
            lowering.call(module.runtimeFunction(nameForArguments("apply_", count)), call.position);
        }
        else
        {
            auto const type = module.runtimeType(nameForArguments("code_", count));
            pushCode(lowering, callee, count);
            if (call.position == CallPosition::Tail)
                lowering.countdown().leave([&] { code.emit(ReturnCallRef, type); });
            else
                lowering.countdown().call([&] { code.emit(CallRef, type); });
        }
        if (call.position == CallPosition::Inner)
            changeRepresentation(module, code, GenericRepresentation, *wanted);
        return {};
    }

    // ---- Function values

    Lowered lowerBuiltin(Lowering& lowering, Expr const& expr, BuiltinExpr const& builtin)
    {
        auto const* const used = lowering.module().tree().findUsedFunction(builtin.target);
        // A value such as `Path.separator` comes from a function without parameters.
        if (used != nullptr && used->arity == 0)
            return lowerBuiltinCall(lowering, expr, CallPosition::Inner, builtin.target);
        return pushFunctionValue(lowering, builtin.target, {}, expr);
    }

    Lowered lowerImport(Lowering& lowering, Expr const& expr, ImportExpr const& import)
    {
        auto& module = lowering.module();
        auto const* const used = module.tree().findUsedFunction(import.target);
        if (used != nullptr && used->arity > 0)
            return pushFunctionValue(lowering, import.target, {}, expr);
        return importValue(module, import.target).and_then([&](LocalStorage const& storage) {
            return representationOf(module, expr.type).transform([&](Representation const& wanted) {
                if (isSessionName(import.target.module))
                    readKept(lowering, storage);
                else
                    storage.read(lowering.code());
                changeRepresentation(module, lowering.code(), storage.representation(), wanted);
            });
        });
    }

    Lowered lowerPartial(Lowering& lowering, Expr const& expr, PartialExpr const& partial)
    {
        auto types = expr.children
                     | std::views::transform([&](ExprId argument) { return lowering.expr(argument).type; })
                     | std::ranges::to<std::vector>();
        if (auto pushed = pushFunctionValue(lowering, partial.target, std::move(types), expr); !pushed)
            return pushed;
        for (auto const argument: expr.children)
            if (auto lowered = lowering.lowerAs(argument, GenericRepresentation); !lowered)
                return lowered;
        auto& module = lowering.module();
        lowering.code().emit(
            ArrayNewFixed, module.runtimeType("arguments"), static_cast<uint32_t>(expr.children.size()));
        lowering.call(module.runtimeFunction("partial"));
        return {};
    }

    /// What a lambda captures.
    struct Capture
    {
        LocalId local {};              ///< The local outside, which has the same number inside.
        Representation representation; ///< How its value looks.
        std::optional<uint32_t> field; ///< Its field in the function value; nothing for a value that is none.
        /// Var for a lambda of the same `letRec`: it may not exist yet when the function value is made, so
        /// the field is set afterwards.
        wasm::Mutability mutability = wasm::Mutability::Const;
    };

    /// A lambda whose generic entry is written.
    struct Closure
    {
        FunctionRef entry {};          ///< The generic entry.
        std::size_t arity = 0;         ///< The number of parameters.
        std::vector<Capture> captures; ///< What it captures.
        TypeRef type {};               ///< The type of the function value, if it captures something.

        /// Whether the function value has fields for captured values.
        [[nodiscard]] bool hasFields() const
        {
            return std::ranges::any_of(captures, [](Capture const& it) { return it.field.has_value(); });
        }
    };

    /// Lists what a lambda captures.
    /// @param lowering The function the lambda stands in.
    /// @param lambda The lambda.
    /// @param group The lambdas of its `letRec`.
    std::vector<Capture> capturesOf(Lowering const& lowering,
                                    LambdaExpr const& lambda,
                                    std::span<RecName const> group)
    {
        auto captures = std::vector<Capture> {};
        auto field = uint32_t { std::to_underlying(FunctionField::FirstCapture) };
        for (auto const local: lambda.captures)
        {
            auto const& representation = lowering.storageOf(local).representation();
            auto const isInGroup = std::ranges::contains(group, local, &RecName::local);
            captures.push_back({
                .local = local,
                .representation = representation,
                .field = representation.layout == Layout::Nothing ? std::nullopt : std::optional { field++ },
                .mutability = isInGroup ? wasm::Mutability::Var : wasm::Mutability::Const,
            });
        }
        return captures;
    }

    /// The type of a function value with the fields for @p captures.
    TypeRef closureType(ModuleContext& module, std::span<Capture const> captures)
    {
        auto const field = [](wasm::ValueType const& type, wasm::Mutability mutability) {
            return wasm::FieldType { .storage = { .value = type }, .mutability = mutability };
        };
        // In the order of FunctionField.
        auto structure =
            wasm::StructType { .fields = { field(wasm::I32, wasm::Mutability::Const),
                                           field(wasm::NonNullFuncRef, wasm::Mutability::Const) } };
        for (auto const& [local, representation, position, mutability]: captures)
            if (position)
                structure.fields.push_back(field(mutability == wasm::Mutability::Var
                                                     ? LocalStorage::slotType(representation)
                                                     : representation.value,
                                                 mutability));
        return module.builder().internType(wasm::SubType {
            .finality = wasm::Finality::Final,
            .supertype = std::to_underlying(module.runtimeType("function")),
            .composite = std::move(structure),
        });
    }

    /// Copies what a lambda captured into locals, at the start of its generic entry.
    Lowered bindCaptures(Lowering& lowering, Closure const& closure)
    {
        auto& code = lowering.code();
        auto const self = code.temporary(closure.hasFields() ? refTo(closure.type) : GenericValue);
        if (closure.hasFields())
        {
            code.emit(LocalGet, code.parameter(0));
            code.emit(RefCast, refTo(closure.type));
            code.emit(LocalSet, self);
        }
        for (auto const& capture: closure.captures)
        {
            auto const& storage = lowering.declareLocal(capture.local, {}, capture.representation);
            if (!capture.field)
                continue;
            auto written = storage.write(code, [&] {
                code.emit(LocalGet, self);
                code.emit(StructGet, closure.type, *capture.field);
                if (capture.mutability == wasm::Mutability::Var)
                    code.emit(RefAsNonNull);
                return Lowered {};
            });
            if (!written)
                return written;
        }
        return {};
    }

    /// Writes the body of the lambda it gets, which leaves the result.
    using WriteLambdaBody = Lowered (*)(Lowering&, Expr const&);

    /// Writes the body as it stands in the tree.
    Lowered lowerLambdaBody(Lowering& lowering, Expr const& expr)
    {
        return lowering.lowerAs(expr.children.front(), lowering.result());
    }

    /// Writes the generic entry of a lambda. It has no other entry, as only its value can be called.
    /// @param lowering The function the lambda stands in.
    /// @param expr The lambda.
    /// @param name Its name for debugging.
    /// @param group The lambdas of its `letRec`.
    /// @param writeBody Writes the body, with the captured locals bound.
    std::expected<Closure, CompileError> compileLambda(Lowering& lowering,
                                                       Expr const& expr,
                                                       std::string_view name,
                                                       std::span<RecName const> group,
                                                       WriteLambdaBody writeBody = lowerLambdaBody)
    {
        auto& module = lowering.module();
        auto const& lambda = std::get<LambdaExpr>(expr.kind);
        if (auto checked = requireChecked(lambda.notChecked, expr.range); !checked)
            return std::unexpected { std::move(checked).error() };

        auto closure = Closure { .entry = {},
                                 .arity = lambda.params.size(),
                                 .captures = capturesOf(lowering, lambda, group),
                                 .type = {} };
        if (closure.hasFields())
            closure.type = closureType(module, closure.captures);
        return addGenericEntry(
                   module,
                   name,
                   lambda.params,
                   expr.range,
                   [&](Lowering& body) {
                       return bindCaptures(body, closure).and_then([&] { return writeBody(body, expr); });
                   })
            .transform([&](FunctionRef entry) {
                closure.entry = entry;
                return std::move(closure);
            });
    }

    /// Pushes the function value of a lambda. The fields of its group are still null.
    void pushClosure(Lowering& lowering, Closure const& closure)
    {
        auto& code = lowering.code();
        if (!closure.hasFields())
        {
            code.emit(GlobalGet, lowering.module().functionValues().add(closure.entry, closure.arity));
            return;
        }
        code.constI32(static_cast<int32_t>(closure.arity));
        code.emit(RefFunc, closure.entry);
        for (auto const& capture: closure.captures)
        {
            if (!capture.field)
                continue;
            if (capture.mutability == wasm::Mutability::Var)
                code.emit(RefNull, LocalStorage::slotType(capture.representation));
            else
                lowering.storageOf(capture.local).read(code);
        }
        code.emit(StructNew, closure.type);
    }

    Lowered lowerLambda(Lowering& lowering, Expr const& expr, LambdaExpr const& /*kind*/)
    {
        return compileLambda(lowering, expr, std::format("{}#lambda", lowering.code().name()), {})
            .transform([&](Closure const& closure) { pushClosure(lowering, closure); });
    }

    /// Pushes a function without parameters for something that is evaluated later.
    /// @param lowering The function it stands in.
    /// @param expr What is evaluated later, a `lazy` or `seq`.
    /// @param captures What its body uses from outside.
    /// @param name What it is, for debugging.
    /// @param writeBody Writes the body of the function.
    Lowered pushDeferred(Lowering& lowering,
                         Expr const& expr,
                         std::span<LocalId const> captures,
                         std::string_view name,
                         WriteLambdaBody writeBody)
    {
        auto const function = Expr {
            .kind = LambdaExpr { .params = {},
                                 .captures = captures | std::ranges::to<std::vector>(),
                                 .notChecked = {} },
            .type = expr.type,
            .range = expr.range,
            .children = expr.children,
            .marks = {},
        };
        return compileLambda(
                   lowering, function, std::format("{}#{}", lowering.code().name(), name), {}, writeBody)
            .transform([&](Closure const& closure) { pushClosure(lowering, closure); });
    }

    Lowered lowerLazy(Lowering& lowering, Expr const& expr, LazyExpr const& lazy)
    {
        return pushDeferred(lowering, expr, lazy.captures, "lazy", lowerLambdaBody).transform([&] {
            lowering.code().emit(RefNull, GenericValue);
            // Its body is not running.
            lowering.code().constI32(0);
            lowering.code().emit(StructNew, lowering.module().runtimeType("lazy"));
        });
    }

    /// Lowers a `seq`: the function makes a frame for a new traversal.
    Lowered lowerSeq(Lowering& lowering, Expr const& expr, SeqExpr const& seq)
    {
        auto const writeStart = [](Lowering& start, Expr const& function) {
            return pushNewFrame(
                start, std::get<LambdaExpr>(function.kind).captures, function.children.front());
        };
        return pushDeferred(lowering, expr, seq.captures, "seq", writeStart).transform([&] {
            lowering.code().emit(StructNew, lowering.module().runtimeType("seq"));
        });
    }

    Lowered lowerLetRec(Lowering& lowering, Expr const& expr, LetRecExpr const& group)
    {
        auto& code = lowering.code();
        for (auto const& [name, child]: std::views::zip(group.names, expr.children))
        {
            auto const representation = representationOf(lowering.module(), lowering.expr(child).type);
            if (!representation)
                return std::unexpected { representation.error() };
            lowering.declareLocal(name.local, name.name, *representation);
        }

        // All are made first and then get each other.
        auto made = std::vector<std::pair<Closure, Temporary>> {};
        for (auto const& [name, child]: std::views::zip(group.names, expr.children))
        {
            auto closure = compileLambda(lowering, lowering.expr(child), name.name, group.names);
            if (!closure)
                return std::unexpected { std::move(closure).error() };
            auto value = code.temporary(
                refTo(closure->hasFields() ? closure->type : lowering.module().runtimeType("function")));
            auto written = lowering.storageOf(name.local).write(code, [&] {
                pushClosure(lowering, *closure);
                code.emit(LocalTee, value);
                return Lowered {};
            });
            if (!written)
                return written;
            made.emplace_back(*std::move(closure), std::move(value));
        }
        for (auto const& [closure, value]: made)
            for (auto const& capture: closure.captures)
            {
                if (capture.mutability == wasm::Mutability::Const)
                    continue;
                code.emit(LocalGet, value);
                lowering.storageOf(capture.local).read(code);
                code.emit(StructSet, closure.type, capture.field.value());
            }
        return {};
    }

    constexpr auto Rules = std::array {
        rule<CallDirectExpr, lowerCallDirect>(),
        rule<CallIndirectExpr, lowerCallIndirect>(),
        rule<BuiltinExpr, lowerBuiltin>(),
        rule<PartialExpr, lowerPartial>(),
        rule<LambdaExpr, lowerLambda>(),
        rule<LetRecExpr, lowerLetRec>(),
        rule<LazyExpr, lowerLazy>(),
        rule<SeqExpr, lowerSeq>(),
        rule<ImportExpr, lowerImport>(),
    };
} // namespace

Lowered pushFunctionValue(Lowering& lowering,
                          Target const& target,
                          std::vector<TypeId> arguments,
                          Expr const& expr)
{
    auto& module = lowering.module();
    if (auto const* const import = std::get_if<ImportRef>(&target))
    {
        lowering.code().emit(GlobalGet, importFunctionValue(module, *import));
        return {};
    }
    if (auto const* const reference = std::get_if<BuiltinRef>(&target))
        if (auto const* const builtin = findBuiltin(reference->name);
            builtin != nullptr && builtin->home == BuiltinHome::Library)
        {
            lowering.code().emit(GlobalGet, importFunctionValue(module, *builtin));
            return {};
        }
    return knownFunction(module, target, std::move(arguments), expr.type)
        .and_then(
            [&](KnownFunction const& function) { return module.functionValues().of(function, expr.range); })
        .transform([&](GlobalRef value) { lowering.code().emit(GlobalGet, value); });
}

std::span<LoweringRule const> functionRules() noexcept
{
    return Rules;
}

} // namespace endo::codegen
