// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/EffectWalk.hpp>
#include <frontend/check/ValueParts.hpp>

/// Texts of values. The text of a ref shows its content, so making it has the effect `state`. Where only a
/// type variable is known, nothing can be counted; so that variable cannot stand for a type that holds a ref
/// (decision R164). Such variables are found from the bodies and carried on from function to function.
namespace endo::frontend
{

EffectWalk::Shown EffectWalk::shownIn(typedtree::TypeId type) const
{
    auto shown = Shown {};
    auto seen = std::set<typedtree::TypeId> {};
    auto left = std::vector { type };
    while (!left.empty())
    {
        auto const next = left.back();
        left.pop_back();
        if (!seen.insert(next).second)
            continue;
        auto const& known = _file.types[next];
        if (auto const* const variable = std::get_if<typedtree::TypeVariable>(&known))
            shown.emplace(_owner, variable->index);
        // The text of these does not show what is in them.
        if (!std::holds_alternative<typedtree::FunctionType>(known)
            && !std::holds_alternative<typedtree::LazyType>(known)
            && !std::holds_alternative<typedtree::SeqType>(known))
            left.append_range(typedtree::partsOf(known));
    }
    return shown;
}

void EffectWalk::show(Shown const& variables)
{
    auto left = std::vector<VariableOfOwner> { variables.begin(), variables.end() };
    while (!left.empty())
    {
        auto const next = left.back();
        left.pop_back();
        if (!_shown.insert(next).second)
            continue;
        // What was given for it before.
        for (auto const& given: std::exchange(_givenFor[next], {}))
        {
            if (given.mismatch)
                _textMismatches.push_back(*given.mismatch);
            left.append_range(given.variables);
        }
    }
}

void EffectWalk::giveFor(VariableOfOwner const& variable, GivenType given)
{
    if (!given.mismatch && given.variables.empty())
        return;
    _givenFor[variable].push_back(std::move(given));
    if (_shown.erase(variable) != 0)
        show({ variable });
}

EffectWalk::GivenType EffectWalk::givenType(syntax::NodeId node,
                                            typedtree::TypeId type,
                                            std::string const& name,
                                            SourceRange range)
{
    auto given = GivenType { .variables = shownIn(type), .mismatch = std::nullopt };
    if (!holdsRef(type))
        return given;
    auto const argument = _refArguments.find(node);
    auto const isKnown = argument != _refArguments.end();
    // `r.value` can only be written for a ref itself.
    auto const* const known = isKnown ? typeAt(argument->second->id) : nullptr;
    auto const isRef = known != nullptr && std::holds_alternative<typedtree::RefType>(*known);
    given.mismatch = EffectMismatch { .kind = EffectMismatch::Kind::Text,
                                      .reason = _refHolders.holds(type) ? EffectMismatch::Reason::Ref
                                                                        : EffectMismatch::Reason::TooLarge,
                                      .range = isKnown ? argument->second->range : range,
                                      .given = {},
                                      .allowed = {},
                                      .taker = name,
                                      .what = isRef ? nameOf(*argument->second) : std::string {},
                                      .helper = {},
                                      .written = {} };
    return given;
}

void EffectWalk::showText(typedtree::TypeId type, syntax::Expr const& value)
{
    show(shownIn(type));
    if (holdsRef(type))
        countEffects({ typedtree::Effect::State }, CauseKind::Ref, nameOf(value), value.range);
}

void EffectWalk::noteRefArgument(syntax::Expr const& call)
{
    auto const* const callee = calleeOf(_file, call);
    if (callee == nullptr)
        return;
    for (auto const* const argument: givenIn(_file, call))
        if (auto const type = typeOf(argument->id); type && holdsRef(*type))
        {
            _refArguments.emplace(functionIn(*callee).id, argument);
            return;
        }
}

} // namespace endo::frontend
