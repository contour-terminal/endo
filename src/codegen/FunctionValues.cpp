// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <format>
#include <ranges>
#include <string>
#include <utility>
#include <variant>

#include <codegen/Builtins.hpp>
#include <codegen/FunctionValues.hpp>
#include <codegen/Lowering.hpp>

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

namespace
{
    /// Binds a parameter of a generic entry.
    /// @param lowering The entry.
    /// @param param The parameter.
    /// @param index Its position, from 0.
    /// @param count The number of parameters.
    Lowered bindParameter(Lowering& lowering, Param const& param, std::size_t index, std::size_t count)
    {
        auto& module = lowering.module();
        auto& code = lowering.code();
        return representationOf(module, param.type).and_then([&](Representation const& representation) {
            auto const isSeparate = count <= MostSeparateArguments;
            // The first parameter is the function value.
            auto const position = static_cast<uint32_t>(index);
            if (isSeparate && representation == GenericRepresentation)
            {
                auto const parameter = code.parameter(position + 1);
                code.setName(parameter, param.name);
                lowering.bind(param.local, LocalStorage { parameter, representation });
                return Lowered {};
            }
            auto const& storage = lowering.declareLocal(param.local, param.name, representation);
            if (representation.layout == Layout::Nothing)
                return Lowered {};
            return storage.write(code, [&] {
                if (isSeparate)
                {
                    code.emit(LocalGet, code.parameter(position + 1));
                }
                else
                {
                    code.emit(LocalGet, code.parameter(1));
                    code.constI32(static_cast<int32_t>(position));
                    code.emit(ArrayGet, module.runtimeType("arguments"));
                }
                changeRepresentation(module, code, GenericRepresentation, representation);
                return Lowered {};
            });
        });
    }

    /// The types of the first @p count parameters of the curried function type @p type, and of what remains.
    std::pair<std::vector<TypeId>, TypeId> uncurried(Tree const& tree, TypeId type, std::size_t count)
    {
        auto parameters = std::vector<TypeId> {};
        while (parameters.size() < count)
        {
            auto const& function = std::get<FunctionType>(tree.types()[type]);
            parameters.push_back(function.parameter);
            type = function.result;
        }
        return { std::move(parameters), type };
    }

    /// Lists the tail calls of a function, those of the lambdas in it left out.
    std::vector<ExprKind const*> tailCallsOf(Tree const& tree, Function const& function)
    {
        auto calls = std::vector<ExprKind const*> {};
        auto pending = std::vector { function.body };
        while (!pending.empty())
        {
            auto const& expr = tree.expr(pending.back());
            pending.pop_back();
            auto const isTailCall = std::visit(
                []<typename Node>([[maybe_unused]] Node const& node) {
                    if constexpr (requires { node.position; })
                        return node.position == CallPosition::Tail;
                    else
                        return false;
                },
                expr.kind);
            if (isTailCall)
                calls.push_back(&expr.kind);
            auto const isFunctionOfItsOwn = std::holds_alternative<LambdaExpr>(expr.kind)
                                            || std::holds_alternative<LazyExpr>(expr.kind)
                                            || std::holds_alternative<SeqExpr>(expr.kind);
            if (isFunctionOfItsOwn)
                continue;
            pending.append_range(expr.children);
            for (auto const& arm: armsOf(expr))
                pending.push_back(arm.body);
        }
        return calls;
    }

    /// Whether @p type is a type variable, whose values are always in generic form.
    bool isVariable(Tree const& tree, TypeId type)
    {
        return std::holds_alternative<TypeVariable>(tree.types()[type]);
    }

    /// Whether a tail call of a built-in returns its result in generic form, as that of any import does. One
    /// that is compiled in place is not called.
    bool returnsGeneric(Tree const& tree, BuiltinRef const& reference)
    {
        auto const* const used = tree.findUsedFunction(reference);
        auto const* const builtin = findBuiltin(reference.name);
        return used != nullptr && builtin != nullptr && builtin->home != BuiltinHome::InPlace
               && (builtin->home == BuiltinHome::Library
                   || isVariable(tree, uncurried(tree, used->type, used->arity).second));
    }
} // namespace

std::string nameForArguments(std::string_view prefix, std::size_t count)
{
    return count <= MostSeparateArguments ? std::format("{}{}", prefix, count)
                                          : std::format("{}many", prefix);
}

std::expected<FunctionRef, CompileError> addGenericEntry(ModuleContext& module,
                                                         std::string_view name,
                                                         std::span<Param const> params,
                                                         SourceRange range,
                                                         std::function<Lowered(Lowering&)> const& writeBody)
{
    auto& code =
        module.builder().addFunction(module.runtimeType(nameForArguments("code_", params.size())), name);
    code.at(range);
    auto lowering = Lowering { module, code, GenericRepresentation };
    lowering.countdown().count();
    for (auto const index: std::views::iota(std::size_t { 0 }, params.size()))
        if (auto bound = bindParameter(lowering, params[index], index, params.size()); !bound)
            return std::unexpected { std::move(bound).error() };
    return writeBody(lowering).transform([&] { return code.ref(); });
}

std::expected<KnownFunction, CompileError> knownFunction(ModuleContext& module,
                                                         Target const& target,
                                                         std::vector<TypeId> arguments,
                                                         TypeId rest)
{
    using Known = std::expected<KnownFunction, CompileError>;
    auto const& tree = module.tree();
    return std::visit(
        core::Overloaded {
            [&](TopLevelRef const& reference) -> Known {
                auto const& function = std::get<Function>(tree.binding(reference.binding).definition);
                return KnownFunction {
                    .target = target,
                    .parameters = function.params | std::views::transform(&Param::type)
                                  | std::ranges::to<std::vector>(),
                    .result = tree.expr(function.body).type,
                };
            },
            [](ImportRef const&) -> Known {
                throw BuilderMisuse { "a function of another module has a value there" };
            },
            [&](BuiltinRef const& reference) -> Known {
                auto const* const builtin = findBuiltin(reference.name);
                auto const* const used = tree.findUsedFunction(reference);
                if (builtin == nullptr || used == nullptr || used->arity == 0)
                    return notSupported(std::format("the built-in '{}' as a value", reference.name));
                // Code that is written in place depends on the types that stand for the generics.
                auto const isInPlace = builtin->home == BuiltinHome::InPlace;
                auto parameters = isInPlace ? std::move(arguments) : std::vector<TypeId> {};
                auto const [others, result] =
                    uncurried(tree, isInPlace ? rest : used->type, used->arity - parameters.size());
                parameters.append_range(others);
                return KnownFunction { .target = target,
                                       .parameters = std::move(parameters),
                                       .result = result };
            },
        },
        target);
}

// ---- FunctionValues

std::expected<GlobalRef, CompileError> FunctionValues::of(KnownFunction const& function, SourceRange range)
{
    if (auto const known = _known.find(function); known != _known.end())
        return known->second;

    auto const name =
        std::visit(core::Overloaded {
                       [&](TopLevelRef const& target) { return _module.tree().binding(target.binding).name; },
                       [](auto const& target) { return target.name; },
                   },
                   function.target);
    auto const params =
        std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(function.parameters.size()))
        | std::views::transform([&](uint32_t index) {
              return Param { .local = LocalId { index }, .name = {}, .type = function.parameters.at(index) };
          })
        | std::ranges::to<std::vector>();
    // As if the source had a lambda that calls the function.
    auto const call = [&](Lowering& lowering) {
        // But it has none.
        lowering.code().addOnly();
        auto arguments = std::vector<ExprId> {};
        for (auto const& param: params)
            arguments.push_back(lowering.invent({ .kind = LocalExpr { param.local },
                                                  .type = param.type,
                                                  .range = range,
                                                  .children = {},
                                                  .marks = {} }));
        auto const body = lowering.invent({ .kind = CallDirectExpr { .target = function.target,
                                                                     .typeArguments = {},
                                                                     .position = CallPosition::Tail },
                                            .type = function.result,
                                            .range = range,
                                            .children = std::move(arguments),
                                            .marks = {} });
        return lowering.lowerAs(body, lowering.result());
    };
    return addGenericEntry(_module, std::format("{}#generic", name), params, range, call)
        .transform([&](FunctionRef entry) {
            return _known.emplace(function, add(entry, params.size())).first->second;
        });
}

GlobalRef FunctionValues::add(FunctionRef entry, std::size_t arity)
{
    auto const type = _module.runtimeType("function");
    return _module.builder().addGlobal(wasm::GlobalType { .type = refTo(type) },
                                       [&](ExpressionBuilder& value) {
                                           value.constI32(static_cast<int32_t>(arity));
                                           value.emit(RefFunc, entry);
                                           value.emit(StructNew, type);
                                       });
}

// ---- The form of results

std::set<BindingId> functionsWithGenericResult(Tree const& tree)
{
    auto generic = std::set<BindingId> {};
    // By function, the ones that call it in tail position.
    auto callers = std::map<BindingId, std::vector<BindingId>> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(tree.bindings().size())))
    {
        auto const id = BindingId { index };
        auto const* const function = std::get_if<Function>(&tree.binding(id).definition);
        if (function == nullptr)
            continue;
        if (isVariable(tree, tree.expr(function->body).type))
            generic.insert(id);
        for (auto const* const call: tailCallsOf(tree, *function))
        {
            auto const* const direct = std::get_if<CallDirectExpr>(call);
            auto const* const callee =
                direct != nullptr ? std::get_if<TopLevelRef>(&direct->target) : nullptr;
            auto const* const builtin =
                direct != nullptr ? std::get_if<BuiltinRef>(&direct->target) : nullptr;
            if (callee != nullptr)
                callers[callee->binding].push_back(id);
            else if (builtin == nullptr || returnsGeneric(tree, *builtin))
                generic.insert(id);
        }
    }

    auto pending = std::vector<BindingId> { generic.begin(), generic.end() };
    while (!pending.empty())
    {
        auto const callee = pending.back();
        pending.pop_back();
        for (auto const caller: callers[callee])
            if (generic.insert(caller).second)
                pending.push_back(caller);
    }
    return generic;
}

} // namespace endo::codegen
