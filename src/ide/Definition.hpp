// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>
#include <vector>

#include <frontend/Analysis.hpp>

namespace endo::ide
{

/// @param analysis A source.
/// @param position A place in it.
/// @return Where the name at the place is defined, maybe in another file. Nothing if there is no name, and
/// for
///         what is built in.
[[nodiscard]] std::optional<frontend::DefinitionPlace> definitionAt(frontend::Analysis const& analysis,
                                                                    frontend::SourcePosition position);

/// Finds the type of a value. For a function, that is the type of what it gives, and for an option, list and
/// the like that of the content.
/// @param analysis A source.
/// @param position A place in it.
/// @return Where the type of the name or expression at the place is defined. Nothing if it is not known, or
///         built in.
[[nodiscard]] std::optional<frontend::DefinitionPlace> typeDefinitionAt(frontend::Analysis const& analysis,
                                                                        frontend::SourcePosition position);

/// The name of a module in the source, and its file.
struct ModuleLink
{
    frontend::SourceRange range; ///< The name behind the `import` or `open`.
    std::filesystem::path file;  ///< The file.
};

/// @param analysis A source.
/// @return The modules that its lines with `import` and `open` name, if they are files.
[[nodiscard]] std::vector<ModuleLink> moduleLinksOf(frontend::Analysis const& analysis);

} // namespace endo::ide
