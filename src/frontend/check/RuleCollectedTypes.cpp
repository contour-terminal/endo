// SPDX-License-Identifier: Apache-2.0
#include <format>
#include <unordered_set>
#include <variant>

#include <frontend/check/RuleParts.hpp>
#include <frontend/check/TypeCircles.hpp>

namespace endo::frontend
{

namespace
{
    /// Reports a type that can reach itself, but has no mark.
    void reportMissing(TypeCircle const& circle, TypeOnCircle const& place, Reports& reports)
    {
        auto const& name = place.type->name;
        if (circle.unknown)
            reports.error(
                name.range,
                std::format("a '{}' may reach itself through '{}', since nothing is known about '{}.{}'",
                            name.name,
                            place.through,
                            circle.unknown->module,
                            circle.unknown->name),
                std::format("correct the module '{}' first", circle.unknown->module));
        else
            reports.error(
                name.range,
                std::format("a '{}' can reach itself through '{}', so counting alone would never free it",
                            name.name,
                            place.through),
                std::format("write 'gc type {}', or refer to others by a number or a name", name.name));
    }
} // namespace

void checkCollectedTypes(RuleInput const& input, Reports& reports)
{
    auto const found = findTypeCircles(input, CircleThrough::RefContent);
    auto onCircle = std::unordered_set<syntax::TypeDecl const*> {};
    for (auto const& circle: found.circles)
        for (auto const& place: circle.types)
        {
            onCircle.insert(place.type);
            // An alias only stands for what it is made of, and that has a type with fields or cases in it.
            if (!place.type->collected && !std::holds_alternative<syntax::AliasDecl>(place.type->definition))
                reportMissing(circle, place, reports);
        }

    for (auto const* const type: found.types)
    {
        if (!type->collected)
            continue;
        if (std::holds_alternative<syntax::AliasDecl>(type->definition))
            reports.error(*type->collected,
                          std::format("'{}' stands for another type, so it cannot be marked with 'gc'",
                                      type->name.name),
                          "mark the records and unions that it is made of");
        // A name that is not known may be meant for one that closes the circle.
        else if (found.isComplete && !onCircle.contains(type))
            reports.error(
                *type->collected,
                std::format("a '{}' cannot reach itself through a ref, so it needs no 'gc'", type->name.name),
                std::format("write: type {} = …", type->name.name));
    }
}

} // namespace endo::frontend
