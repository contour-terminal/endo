// SPDX-License-Identifier: Apache-2.0
#include <frontend/check/Lowerer.hpp>

/// Properties: one or two functions, which are called where the property is used.
namespace endo::frontend
{

using syntax::AccessorKind;

std::nullopt_t Lowerer::statement(syntax::Stmt const& /*statement*/, syntax::PropertyDecl const& property)
{
    // Neither of them can use itself.
    auto const definition = syntax::Let {};
    for (auto const& accessor: property.accessors)
        if (auto const* const target = targetOf(accessor.function.target->id))
            topFunction(definition, accessor.function, std::get<TopLevelRef>(*target));
    return std::nullopt;
}

std::string Lowerer::nameInTree(ResolvedBinding const& binding)
{
    return accessorName(binding.name,
                        binding.kind == BindingKind::Setter ? AccessorKind::Set : AccessorKind::Get);
}

bool Lowerer::isProperty(Target const& target, AccessorKind half) const
{
    if (auto const* const own = std::get_if<TopLevelRef>(&target))
        return _file.resolved.bindings.at(std::to_underlying(own->binding)).kind
               == (half == AccessorKind::Get ? BindingKind::Getter : BindingKind::Setter);
    auto const* const import = std::get_if<ImportRef>(&target);
    return import != nullptr
           && _declarations.findModule(import->module)->values.at(import->name).kind != ValueKind::Value;
}

ExprId Lowerer::readProperty(syntax::Expr const& name, Target const& target, Position position)
{
    return callAccessor(target, AccessorKind::Get, unitAt(name.range), typeOf(name), name.range, position);
}

ExprId Lowerer::writeProperty(syntax::Expr const& expr,
                              Target const& target,
                              syntax::Expr const& value,
                              Position position)
{
    return callAccessor(target, AccessorKind::Set, lower(value), _unit, expr.range, position);
}

ExprId Lowerer::callAccessor(Target const& target,
                             AccessorKind half,
                             ExprId argument,
                             TypeId type,
                             SourceRange range,
                             Position position)
{
    auto const call = [&](typedtree::Target function) {
        return add(typedtree::CallDirectExpr { .target = std::move(function),
                                               .typeArguments = {},
                                               .position = position },
                   type,
                   range,
                   { argument });
    };
    auto const* const import = std::get_if<ImportRef>(&target);
    if (import == nullptr)
        return call(std::get<TopLevelRef>(target));
    auto const* const used = _uses.accessor(*import, half);
    return used == nullptr ? lost(range, not_lowered::LargeTypes) : call(typedtree::toTarget(used->target));
}

} // namespace endo::frontend
