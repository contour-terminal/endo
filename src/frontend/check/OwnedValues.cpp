// SPDX-License-Identifier: Apache-2.0
#include <utility>
#include <variant>

#include <frontend/check/OwnedValues.hpp>
#include <frontend/check/ValueParts.hpp>

namespace endo::frontend
{

namespace
{
    using typedtree::TypeId;

    /// What messages say about a value of which only the type variable is known.
    constexpr auto AnyKind = OwnedKind { .finishedBy = {}, .verb = "finish", .participle = "finished" };

    [[nodiscard]] bool isCode(typedtree::Type const& type)
    {
        return std::holds_alternative<typedtree::FunctionType>(type)
               || std::holds_alternative<typedtree::LazyType>(type)
               || std::holds_alternative<typedtree::SeqType>(type);
    }

    [[nodiscard]] bool isCodeOrOpen(typedtree::Type const& type)
    {
        return isCode(type) || std::holds_alternative<typedtree::TypeVariable>(type);
    }

    /// Finds values of the kinds.
    /// @param variables Whether a type variable counts.
    [[nodiscard]] HeldTypes::Wanted oneOf(OwnedKinds const& kinds, bool variables)
    {
        return [&kinds, variables](typedtree::Type const& type) {
            return kinds.find(type) != nullptr
                   || (variables && std::holds_alternative<typedtree::TypeVariable>(type));
        };
    }
} // namespace

OwnedValues::OwnedValues(RuleInput const& input):
    _catalogue { input.catalogue },
    _file { input.file },
    _kinds { input.catalogue.ownedKinds() },
    _held { input.file, input.imported, oneOf(_kinds, false), HeldTypes::Content::AlsoLater },
    _code { input.file, input.imported, &isCode, HeldTypes::Content::AlsoLater },
    _codeOrOpen { input.file, input.imported, &isCodeOrOpen, HeldTypes::Content::AlsoLater },
    _heldOrOpen { input.file, input.imported, oneOf(_kinds, true), HeldTypes::Content::AlsoLater },
    _givenOrOpen { input.file, input.imported, oneOf(_kinds, true), HeldTypes::Content::AlsoCalls }
{
    for (auto const* const module: reachableModules(input.imported))
        _modules.emplace(module->name, module);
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
    auto const* const value = valueOf(*import);
    return value != nullptr && value->kind != ValueKind::Value;
}

ModuleValue const* OwnedValues::valueOf(ImportRef const& import) const
{
    auto const module = _modules.find(import.module);
    if (module == _modules.end())
        return nullptr;
    auto const value = module->second->values.find(import.name);
    return value == module->second->values.end() ? nullptr : &value->second;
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
    return type && _heldOrOpen.canHold(*type);
}

bool OwnedValues::isKnownToHold(syntax::NodeId node)
{
    auto const type = typeOf(node);
    return type && _heldOrOpen.holds(*type);
}

bool OwnedValues::canGive(syntax::NodeId node)
{
    auto const type = typeOf(node);
    return type && _givenOrOpen.canHold(*type);
}

bool OwnedValues::holdsCode(syntax::NodeId node)
{
    auto const type = typeOf(node);
    return type && _code.canHold(*type);
}

bool OwnedValues::canHoldCode(syntax::NodeId node)
{
    auto const type = typeOf(node);
    return type && _codeOrOpen.canHold(*type);
}

bool OwnedValues::holdsKind(syntax::NodeId node)
{
    auto const type = typeOf(node);
    return type && _held.canHold(*type);
}

bool OwnedValues::isKnownToHoldKind(syntax::NodeId node)
{
    auto const type = typeOf(node);
    return type && _held.holds(*type);
}

bool OwnedValues::isOnlyField(syntax::NodeId record, std::string_view field)
{
    auto const type = typeOf(record);
    return type && !_heldOrOpen.canOtherFieldsHold(*type, { field });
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

} // namespace endo::frontend
