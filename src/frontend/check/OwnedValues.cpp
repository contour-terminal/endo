// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/OwnedValues.hpp>
#include <frontend/check/ValueParts.hpp>

namespace endo::frontend
{

namespace
{
    using typedtree::TypeId;

    /// What messages say about a value of which only the type variable is known.
    constexpr auto AnyKind = OwnedKind { .finishedBy = {}, .verb = "finish", .participle = "finished" };

    /// Finds values of the kinds.
    /// @param variables Whether a type variable counts.
    [[nodiscard]] HeldTypes::Wanted oneOf(OwnedKinds const& kinds, bool variables)
    {
        return [&kinds, variables](typedtree::Type const& type) {
            return kinds.find(type) != nullptr
                   || (variables && std::holds_alternative<typedtree::TypeVariable>(type));
        };
    }

    /// @return The type behind all parameters.
    [[nodiscard]] TypeId resultOf(typedtree::TypeTable const& types, TypeId type)
    {
        while (auto const* const function = std::get_if<typedtree::FunctionType>(&types[type]))
            type = function->result;
        return type;
    }
} // namespace

OwnedValues::OwnedValues(RuleInput const& input):
    _catalogue { input.catalogue },
    _file { input.file },
    _kinds { input.catalogue.ownedKinds() },
    _held { input.file, input.imported, oneOf(_kinds, false), HeldTypes::Content::AlsoLater },
    _heldOrOpen { input.file, input.imported, oneOf(_kinds, true), HeldTypes::Content::AlsoLater }
{
    for (auto const* const module: reachableModules(input.imported))
        _modules.emplace(module->name, module);
}

void OwnedValues::define(syntax::Pattern const& name)
{
    auto const* const local = localOf(name.id);
    if (local == nullptr)
        return;
    if (auto const type = typeOf(name.id))
        _defined.insert_or_assign(*local, *type);
    else
        _defined.erase(*local);
}

Target const* OwnedValues::targetOf(syntax::NodeId node) const
{
    auto const target = _file.resolved.targets.find(node);
    return target == _file.resolved.targets.end() ? nullptr : &target->second;
}

typedtree::LocalId const* OwnedValues::localOf(syntax::NodeId node) const
{
    auto const* const target = targetOf(node);
    auto const* const local = target == nullptr ? nullptr : std::get_if<LocalRef>(target);
    return local == nullptr ? nullptr : &local->local;
}

bool OwnedValues::isPropertyRead(Target const& target) const
{
    if (auto const* const own = std::get_if<TopLevelRef>(&target))
        return _file.resolved.bindings.at(std::to_underlying(own->binding)).kind == BindingKind::Getter;
    auto const* const import = std::get_if<ImportRef>(&target);
    if (import == nullptr)
        return false;
    auto const module = _modules.find(import->module);
    if (module == _modules.end())
        return false;
    auto const value = module->second->values.find(import->name);
    return value != module->second->values.end() && value->second.kind != ValueKind::Value;
}

Target const* OwnedValues::functionOf(syntax::Expr const& function) const
{
    auto const& named = functionIn(function);
    auto const member = _file.members.find(named.id);
    return member == _file.members.end() ? targetOf(named.id) : &member->second.function;
}

std::optional<TypeId> OwnedValues::typeOf(syntax::NodeId node) const
{
    auto const type = _file.typeOf.find(node);
    return type == _file.typeOf.end() ? std::nullopt : std::optional { type->second };
}

bool OwnedValues::isFunction(syntax::NodeId node) const
{
    auto const* const type = typeOfNode(_file, node);
    return type != nullptr && std::holds_alternative<typedtree::FunctionType>(*type);
}

bool OwnedValues::canHold(syntax::NodeId node)
{
    auto const type = typeOf(node);
    return type && _heldOrOpen.holds(*type);
}

OwnedKind const* OwnedValues::kindOf(syntax::NodeId node) const
{
    auto const* const type = typeOfNode(_file, node);
    return type == nullptr ? nullptr : _kinds.find(*type);
}

OwnedKind const& OwnedValues::kindIn(syntax::NodeId node, syntax::NodeId otherwise)
{
    for (auto const each: { node, otherwise })
        if (auto const type = typeOf(each))
            if (auto const* const held = _held.find(*type))
                return *_kinds.find(*held);
    return AnyKind;
}

bool OwnedValues::isFinishing(syntax::Expr const& function) const
{
    auto const* const target = targetOf(functionIn(function).id);
    auto const* const builtin = target == nullptr ? nullptr : std::get_if<BuiltinRef>(target);
    return builtin != nullptr && _kinds.isFinishing(builtin->name);
}

bool OwnedValues::declaresNew(syntax::Expr const& function)
{
    auto const ofFile = [&](std::optional<TypeId> type) {
        return type && _held.holds(resultOf(_file.types, *type));
    };
    auto const ofScheme = [&](Scheme const& scheme) {
        return _held.holdsIn(scheme.types, resultOf(scheme.types, scheme.type));
    };
    auto const& named = functionIn(function);
    auto const* const target = functionOf(function);
    if (target == nullptr)
        return ofFile(typeOf(named.id));
    if (std::holds_alternative<CaseRef>(*target))
        return false;
    if (auto const* const own = std::get_if<TopLevelRef>(target))
        return ofFile(typeOf(_file.resolved.bindings.at(std::to_underlying(own->binding)).node));
    if (auto const* const local = std::get_if<LocalRef>(target))
        if (auto const defined = _defined.find(local->local); defined != _defined.end())
            return ofFile(defined->second);
    if (auto const* const builtin = std::get_if<BuiltinRef>(target))
    {
        auto const* const known = _catalogue.findFunction(builtin->name);
        return known != nullptr && ofScheme(known->type);
    }
    if (auto const* const import = std::get_if<ImportRef>(target))
    {
        auto const module = _modules.find(import->module);
        if (module == _modules.end())
            return false;
        auto const value = module->second->values.find(import->name);
        return value != module->second->values.end() && value->second.type && ofScheme(*value->second.type);
    }
    return ofFile(typeOf(named.id));
}

bool OwnedValues::passesOn(syntax::Expr const& call)
{
    auto const* const callee = calleeOf(_file, call);
    if (callee == nullptr || caseOf(_file, *callee) != nullptr || isFunction(call.id) || !canHold(call.id))
        return false;
    // Of `f >> g`, each one can give a value of its own.
    auto left = std::vector { callee };
    while (!left.empty())
    {
        auto const& next = functionIn(*left.back());
        left.pop_back();
        auto const* const both = std::get_if<syntax::Binary>(&next.node);
        if (both != nullptr
            && (both->op == syntax::BinaryOp::ComposeForward
                || both->op == syntax::BinaryOp::ComposeBackward))
            left.append_range(std::array { both->left.get(), both->right.get() });
        // The type of a function that is written there is that of its use.
        else if (!std::holds_alternative<syntax::Lambda>(next.node)
                 && !std::holds_alternative<syntax::PlaceholderLambda>(next.node) && declaresNew(next))
            return false;
    }
    return true;
}

} // namespace endo::frontend
