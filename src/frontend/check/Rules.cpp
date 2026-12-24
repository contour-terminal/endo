// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <utility>
#include <variant>

#include <frontend/check/RuleParts.hpp>
#include <frontend/check/Rules.hpp>

namespace endo::frontend
{

namespace
{
    /// Of several errors at one place, the first one stays; so the rule that says more stands first.
    constexpr auto Rules = std::array {
        &checkClosedValues, &checkClosedResults,     &checkUnusedValues,
        &checkLostResults,  &checkCapturedVariables, &checkPlaces,
        &checkYields,       &checkRecursiveTypes,    &checkExportedFunctions,
    };
} // namespace

typedtree::Type const* typeOfNode(TypedFile const& file, syntax::NodeId node)
{
    auto const found = file.typeOf.find(node);
    return found == file.typeOf.end() ? nullptr : &file.types[found->second];
}

bool mustBeClosed(Catalogue const& catalogue, typedtree::Type const& type)
{
    auto const* const named = std::get_if<typedtree::NamedType>(&type);
    if (named == nullptr || named->module != BuiltinModule)
        return false;
    auto const* const known = catalogue.findType(named->name);
    return known != nullptr && !known->closedBy.empty();
}

void checkRules(TypedFile const& file,
                Catalogue const& catalogue,
                ModuleExports const& imported,
                Diagnostics& diagnostics,
                SessionPart const* part)
{
    auto const input = RuleInput { .file = file, .catalogue = catalogue, .imported = imported, .part = part };
    auto reports = Reports {};
    for (auto const rule: Rules)
        rule(input, reports);
    std::move(reports).moveTo(diagnostics);
}

} // namespace endo::frontend
