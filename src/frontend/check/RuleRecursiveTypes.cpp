// SPDX-License-Identifier: Apache-2.0
#include <format>

#include <frontend/check/RuleParts.hpp>
#include <frontend/check/TypeCircles.hpp>

namespace endo::frontend
{

void checkRecursiveTypes(RuleInput const& input, Reports& reports)
{
    // One error for each circle.
    for (auto const& circle: findTypeCircles(input, CircleThrough::FunctionArgument).circles)
        reports.error(
            circle.range,
            std::format("the type '{}' refers to itself in a function's argument", circle.by->name.name),
            "take the function out of the type, and write it as a definition of its own");
}

} // namespace endo::frontend
