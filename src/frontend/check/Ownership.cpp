// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <functional>
#include <ranges>
#include <utility>
#include <variant>

#include <frontend/check/KeptValues.hpp>
#include <frontend/check/OwnershipAnalysis.hpp>
#include <frontend/check/ValueParts.hpp>
#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend
{

namespace
{
    /// What messages say about a value of which only the type variable is known.
    constexpr auto AnyKind = OwnedKind { .finishedBy = {}, .verb = "finish", .participle = "finished" };

    [[nodiscard]] bool isVariable(typedtree::Type const& type)
    {
        return std::holds_alternative<typedtree::TypeVariable>(type);
    }

    /// @return The type behind all parameters.
    [[nodiscard]] typedtree::TypeId resultOf(typedtree::TypeTable const& types, typedtree::TypeId type)
    {
        while (auto const* const function = std::get_if<typedtree::FunctionType>(&types[type]))
            type = function->result;
        return type;
    }
} // namespace

Ownership findOwnership(RuleInput const& input, Reports& reports)
{
    return OwnershipAnalysis { input, reports }.run();
}

OwnershipAnalysis::OwnershipAnalysis(RuleInput const& input, Reports& reports):
    _input { input },
    _file { input.file },
    _kinds { input.catalogue.ownedKinds() },
    _reports { reports },
    _held { input.file,
            input.imported,
            [this](typedtree::Type const& type) { return _kinds.find(type) != nullptr; },
            HeldTypes::Content::AlsoLater },
    _heldOrOpen { input.file,
                  input.imported,
                  [this](typedtree::Type const& type) {
                      return isVariable(type) || _kinds.find(type) != nullptr;
                  },
                  HeldTypes::Content::AlsoLater }
{
    for (auto const* const module: reachableModules(input.imported))
        _modules.emplace(module->name, module);
}

Ownership OwnershipAnalysis::run() &&
{
    visitAll(_file.resolved.file);
    return std::move(_result);
}

// {{{ The walk

void OwnershipAnalysis::found(syntax::Pattern const& name, syntax::NamePattern const& /*node*/)
{
    auto const* const local = localOf(name.id);
    if (local == nullptr)
        return;
    _givenOn.erase(*local);
    _newElements.erase(*local);
    if (auto const type = _file.typeOf.find(name.id); type != _file.typeOf.end())
        _declared.insert_or_assign(*local, type->second);
    else
        _declared.erase(*local);
}

void OwnershipAnalysis::found(syntax::Stmt const& /*statement*/, syntax::Let const& let)
{
    // Each definition of a `let rec … and` can use the later ones.
    for (auto const& binding: let.bindings)
        if (auto const* const name = std::get_if<syntax::NamePattern>(&binding.target->node))
            found(*binding.target, *name);
}

void OwnershipAnalysis::visitExpr(syntax::Expr const& expr)
{
    if (auto const* const match = std::get_if<syntax::Match>(&expr.node))
        visitArms(match->arms, *match->subject, ArmsOf::Match);
    else if (auto const* const attempt = std::get_if<syntax::TryWith>(&expr.node))
        visitArms(attempt->arms, *attempt->body, ArmsOf::Try);
    else
        this->RuleWalk::visit(expr);
    warnOfUnfinished(expr);
}

void OwnershipAnalysis::visitArms(std::span<syntax::Arm const> arms,
                                  syntax::Expr const& subject,
                                  ArmsOf whole)
{
    visit(subject);
    for (auto const& arm: arms)
    {
        auto const inMatch = &arm == &arms.front() ? ArmPlace::First : ArmPlace::Later;
        visit(*arm.pattern);
        if (arm.guard)
            visit(*arm.guard);
        auto end = endOf(arm, subject, whole == ArmsOf::Try ? ArmPlace::Try : inMatch);
        visit(*arm.body);
        // Only what gets the value of the arm has something new; until then, it belongs to the names.
        _givenOn.insert_range(end.givenOn);
        if (!end.finishes.empty() || !end.givenOn.empty())
            _result.arms.insert_or_assign(arm.pattern->id, std::move(end));
    }
}

// }}}
// {{{ Names and types

Target const* OwnershipAnalysis::targetOf(syntax::NodeId node) const
{
    auto const target = _file.resolved.targets.find(node);
    return target == _file.resolved.targets.end() ? nullptr : &target->second;
}

typedtree::LocalId const* OwnershipAnalysis::localOf(syntax::NodeId node) const
{
    auto const* const target = targetOf(node);
    auto const* const local = target == nullptr ? nullptr : std::get_if<LocalRef>(target);
    return local == nullptr ? nullptr : &local->local;
}

bool OwnershipAnalysis::isPropertyRead(Target const& target) const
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

bool OwnershipAnalysis::isFunction(syntax::NodeId node) const
{
    auto const* const type = typeOfNode(_file, node);
    return type != nullptr && std::holds_alternative<typedtree::FunctionType>(*type);
}

bool OwnershipAnalysis::canHold(syntax::NodeId node)
{
    auto const type = _file.typeOf.find(node);
    return type != _file.typeOf.end() && _heldOrOpen.holds(type->second);
}

ExprTest OwnershipAnalysis::holdTest()
{
    return [this](syntax::Expr const& part) {
        return canHold(part.id);
    };
}

OwnedKind const* OwnershipAnalysis::kindOf(syntax::NodeId node) const
{
    auto const* const type = typeOfNode(_file, node);
    return type == nullptr ? nullptr : _kinds.find(*type);
}

OwnedKind const& OwnershipAnalysis::kindIn(syntax::NodeId node, syntax::NodeId otherwise)
{
    for (auto const each: { node, otherwise })
        if (auto const type = _file.typeOf.find(each); type != _file.typeOf.end())
            if (auto const* const held = _held.find(type->second))
                return *_kinds.find(*held);
    return AnyKind;
}

// }}}
// {{{ What is new

syntax::Expr const& OwnershipAnalysis::rootOf(syntax::Expr const& kept) const
{
    auto const* source = &kept;
    while (true)
    {
        auto const* const paren = std::get_if<syntax::Paren>(&source->node);
        auto const* const index = std::get_if<syntax::Index>(&source->node);
        auto const* const field = std::get_if<syntax::Field>(&source->node);
        if (paren != nullptr)
            source = paren->inner.get();
        else if (index != nullptr)
            source = index->base.get();
        else if (field != nullptr && targetOf(source->id) == nullptr)
            source = field->base.get();
        else // `M.x` is a name too.
            return *source;
    }
}

std::string_view OwnershipAnalysis::rootName(syntax::Expr const& kept) const
{
    auto const& root = rootOf(kept);
    if (auto const* const field = std::get_if<syntax::Field>(&root.node))
        return field->name;
    auto const* const name = std::get_if<syntax::Name>(&root.node);
    return name == nullptr ? std::string_view { "_" } : std::string_view { name->name };
}

syntax::Expr const* OwnershipAnalysis::ownerOf(syntax::Expr const& expr)
{
    // `None` is a name too, but not that of a value which something else finishes.
    auto const* const target = targetOf(expr.id);
    if ((target != nullptr && std::holds_alternative<CaseRef>(*target)) || !canHold(expr.id))
        return nullptr;
    if (isKept(_file, expr, std::bind_front(&OwnershipAnalysis::isPropertyRead, this)))
    {
        auto const* const local = localOf(rootOf(expr).id);
        auto const isNew = local != nullptr && (_newElements.contains(*local) || _givenOn.contains(*local));
        return isNew ? nullptr : &expr;
    }
    for (auto const* const value: valuesIn(_file, expr, CallResult::MayBeArgument))
        if (auto const* const owner = ownerOf(*value))
            return owner;

    auto const* const comprehension = std::get_if<syntax::Comprehension>(&expr.node);
    if (comprehension == nullptr)
        return nullptr;
    // What it runs over is new, and so are the elements that its body names.
    auto outside = _newElements;
    for (auto const& generator: comprehension->generators)
        syntax::forEachName(*generator.pattern, [&](syntax::Pattern const& name) {
            if (auto const* const element = localOf(name.id))
                _newElements.insert(*element);
        });
    auto const* const owner = ownerOf(*comprehension->body);
    _newElements = std::move(outside);
    return owner;
}

bool OwnershipAnalysis::makesNew(syntax::Expr const& function)
{
    auto const& named = functionIn(function);
    if (auto const* const lambda = std::get_if<syntax::Lambda>(&named.node))
        return canBeNew(*lambda->body);
    if (auto const* const lambda = std::get_if<syntax::PlaceholderLambda>(&named.node))
        return canBeNew(*lambda->body);
    if (auto const* const both = std::get_if<syntax::Binary>(&named.node);
        both != nullptr
        && (both->op == syntax::BinaryOp::ComposeForward || both->op == syntax::BinaryOp::ComposeBackward))
        return makesNew(*both->left) || makesNew(*both->right);

    // What stands for a type variable was given to it, so the type counts that the function is declared with.
    auto const ofFile = [&](std::optional<typedtree::TypeId> type) {
        return type && _held.holds(resultOf(_file.types, *type));
    };
    auto const ofScheme = [&](Scheme const& scheme) {
        return _held.holdsIn(scheme.types, resultOf(scheme.types, scheme.type));
    };
    auto const typeOf = [&](syntax::NodeId node) {
        auto const type = _file.typeOf.find(node);
        return type == _file.typeOf.end() ? std::nullopt : std::optional { type->second };
    };
    auto const member = _file.members.find(named.id);
    auto const* const target = member == _file.members.end() ? targetOf(named.id) : &member->second.function;
    if (target == nullptr)
        return ofFile(typeOf(named.id));
    if (std::holds_alternative<CaseRef>(*target))
        return false;
    if (auto const* const own = std::get_if<TopLevelRef>(target))
        return ofFile(typeOf(_file.resolved.bindings.at(std::to_underlying(own->binding)).node));
    if (auto const* const local = std::get_if<LocalRef>(target))
        if (auto const declared = _declared.find(local->local); declared != _declared.end())
            return ofFile(declared->second);
    if (auto const* const builtin = std::get_if<BuiltinRef>(target))
    {
        auto const* const known = _input.catalogue.findFunction(builtin->name);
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

bool OwnershipAnalysis::canBeNew(syntax::Expr const& expr)
{
    auto const* const target = targetOf(expr.id);
    if ((target != nullptr && std::holds_alternative<CaseRef>(*target)) || !canHold(expr.id))
        return false;
    if (target != nullptr && isPropertyRead(*target))
        return true;
    if (isKept(_file, expr, std::bind_front(&OwnershipAnalysis::isPropertyRead, this)))
        return ownerOf(expr) == nullptr;
    auto const canGiveNew = [&](syntax::Expr const* value) {
        return isFunction(value->id) ? makesNew(*value) : canBeNew(*value);
    };
    if (auto const* const callee = calleeOf(_file, expr))
        return makesNew(*callee) || std::ranges::any_of(givenIn(_file, expr), canGiveNew);
    if (auto const* const list = std::get_if<syntax::Comprehension>(&expr.node);
        list != nullptr && canBeNew(*list->body))
        return true;
    return std::ranges::any_of(valuesIn(_file, expr, CallResult::MayBeArgument), canGiveNew);
}

bool OwnershipAnalysis::isFinishing(syntax::Expr const& function) const
{
    auto const* const target = targetOf(functionIn(function).id);
    auto const* const builtin = target == nullptr ? nullptr : std::get_if<BuiltinRef>(target);
    return builtin != nullptr && _kinds.isFinishing(builtin->name);
}

// }}}

} // namespace endo::frontend
