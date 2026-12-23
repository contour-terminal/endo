// SPDX-License-Identifier: Apache-2.0
#include <ide/Definition.hpp>

namespace endo::ide
{

std::optional<frontend::DefinitionPlace> definitionAt(frontend::Analysis const& analysis,
                                                      frontend::SourcePosition position)
{
    auto const* const name = analysis.nameAt(position);
    return name == nullptr ? std::nullopt : name->symbol->definition;
}

} // namespace endo::ide
