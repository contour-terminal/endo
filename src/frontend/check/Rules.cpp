// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <utility>
#include <variant>

#include <frontend/check/CommandWords.hpp>
#include <frontend/check/RuleParts.hpp>
#include <frontend/check/Rules.hpp>

namespace endo::frontend
{

namespace
{
    /// Of several errors at one place, the first one stays; so the rule that says more stands first.
    constexpr auto Rules = std::array {
        &checkClosedValues,      &checkClosedResults,  &checkUnusedValues, &checkLostResults,
        &checkCapturedVariables, &checkPlaces,         &checkYields,       &checkRecursiveTypes,
        &checkExportedFunctions, &checkOptionValues,   &checkAliases,      &checkReservedNames,
        &checkCollectedTypes,    &checkConstantFloats, &checkLending,      &checkValueParameters,
        &checkThreads,
    };
} // namespace

typedtree::Type const* typeOfNode(TypedFile const& file, syntax::NodeId node)
{
    auto const found = file.typeOf.find(node);
    return found == file.typeOf.end() ? nullptr : &file.types[found->second];
}

bool mustBeClosed(TypedFile const& file, typedtree::Type const& type)
{
    auto const* const kind = file.ownedKinds.find(type);
    return kind != nullptr && std::holds_alternative<BuiltinRef>(kind->function);
}

Ownership checkRules(TypedFile const& file,
                     Catalogue const& catalogue,
                     ModuleExports const& imported,
                     Diagnostics& diagnostics,
                     SessionPart const* part)
{
    auto input = RuleInput {
        .file = file, .catalogue = catalogue, .imported = imported, .part = part, .ownership = nullptr
    };
    auto aboutOwners = Reports {};
    auto ownership = findOwnership(input, aboutOwners);
    input.ownership = &ownership;

    auto reports = Reports {};
    for (auto const rule: Rules)
        rule(input, reports);
    std::move(reports).moveTo(diagnostics);
    // What follows can come from a mistake that is reported already.
    if (!diagnostics.hasErrors() && areWordsCorrect(file.resolved.file, diagnostics))
        std::move(aboutOwners).moveTo(diagnostics);
    return ownership;
}

} // namespace endo::frontend
