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

namespace
{
    /// @param isHidden Tells which types say nothing about what is in them.
    /// @return The numbers of the type variables in a type.
    template <typename IsHidden>
    [[nodiscard]] std::vector<uint32_t> variablesIn(typedtree::TypeTable const& types,
                                                    typedtree::TypeId type,
                                                    IsHidden const& isHidden)
    {
        auto found = std::vector<uint32_t> {};
        auto seen = std::set<typedtree::TypeId> {};
        auto left = std::vector { type };
        while (!left.empty())
        {
            auto const next = left.back();
            left.pop_back();
            if (!seen.insert(next).second)
                continue;
            auto const& known = types[next];
            if (auto const* const variable = std::get_if<typedtree::TypeVariable>(&known))
                found.push_back(variable->index);
            if (!isHidden(known))
                left.append_range(typedtree::partsOf(known));
        }
        return found;
    }
} // namespace

EffectWalk::Variables EffectWalk::shownIn(typedtree::TypeId type) const
{
    // The text of these does not show what is in them.
    auto const isHidden = [](typedtree::Type const& each) {
        return std::holds_alternative<typedtree::FunctionType>(each)
               || std::holds_alternative<typedtree::LazyType>(each)
               || std::holds_alternative<typedtree::SeqType>(each);
    };
    auto shown = Variables {};
    for (auto const index: variablesIn(_file.types, type, isHidden))
        shown.emplace(_owner, index);
    return shown;
}

EffectWalk::Variables EffectWalk::keptIn(typedtree::TypeId type) const
{
    // What a function keeps is not in its type, and counted where it is kept.
    auto const isHidden = [](typedtree::Type const& each) {
        return std::holds_alternative<typedtree::FunctionType>(each);
    };
    auto kept = Variables {};
    for (auto const index: variablesIn(_file.types, type, isHidden))
        kept.emplace(_owner, index);
    return kept;
}

void EffectWalk::check(GivenType const& given)
{
    if (given.mismatch)
        _textMismatches.push_back(*given.mismatch);
    if (given.arrows.empty())
        return;
    // A function can do anything but use a ref.
    auto const limited = _shapes.limited({ .kind = EffectMismatch::Kind::Kept,
                                           .allowed = typedtree::EffectSet { typedtree::Effect::Process,
                                                                             typedtree::Effect::Gc,
                                                                             typedtree::Effect::Threads }
                                                      | typedtree::EffectSet::locksFrom(0),
                                           .taker = given.taker });
    auto const place = _shapes.addPlace({ .range = given.range, .kind = std::nullopt, .name = {} });
    for (auto const arrow: given.arrows)
        _shapes.connect({ .from = arrow, .to = limited, .place = place });
}

void EffectWalk::limit(LimitedVariables& limited, Variables const& variables)
{
    auto left = std::vector<VariableOfOwner> { variables.begin(), variables.end() };
    while (!left.empty())
    {
        auto const next = left.back();
        left.pop_back();
        if (!limited.found.insert(next).second)
            continue;
        // What was given for it before.
        for (auto const& given: std::exchange(limited.given[next], {}))
        {
            check(given);
            left.append_range(given.variables);
        }
    }
}

bool EffectWalk::isFree(GivenType const& given)
{
    return !given.mismatch && given.variables.empty() && given.arrows.empty();
}

void EffectWalk::giveFor(LimitedVariables& limited, VariableOfOwner const& variable, GivenType given)
{
    if (isFree(given))
        return;
    limited.given[variable].push_back(std::move(given));
    if (limited.found.erase(variable) != 0)
        limit(limited, { variable });
}

EffectWalk::GivenType EffectWalk::givenType(syntax::NodeId node,
                                            typedtree::TypeId type,
                                            std::string const& name,
                                            SourceRange range)
{
    auto given = GivenType {
        .variables = shownIn(type), .mismatch = std::nullopt, .arrows = {}, .taker = name, .range = range
    };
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

EffectWalk::GivenType EffectWalk::givenToKeep(
    syntax::NodeId node, typedtree::TypeId type, ShapeId shape, std::string const& name, SourceRange range)
{
    auto given = givenType(node, type, name, range);
    given.variables = keptIn(type);
    if (given.mismatch)
        given.mismatch->kind = EffectMismatch::Kind::Kept;
    _shapes.forEachArrow(shape, ArrowPosition::Given, [&](EffectNode arrow, ArrowPosition position) {
        if (position != ArrowPosition::Taken)
            given.arrows.push_back(arrow);
    });
    return given;
}

void EffectWalk::showText(typedtree::TypeId type, syntax::Expr const& value)
{
    limit(_shown, shownIn(type));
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
