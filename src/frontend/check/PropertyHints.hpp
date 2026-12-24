// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <string_view>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/catalogue/ShellProperties.hpp>
#include <frontend/syntax/Syntax.hpp>

/// What to write in place of the names and texts that set the properties of the shell before.
namespace endo::frontend
{

/// @param property A property.
/// @param catalogue Has its type.
/// @return The cases of its type, for a hint; empty if it is no union.
[[nodiscard]] std::string casesHint(ShellProperty const& property, Catalogue const& catalogue);

/// @param property A property.
/// @param catalogue Has the cases of its type.
/// @param name An unknown name that is assigned to it, as in `Prompt.layout <- SingleLine`.
/// @return How to write it if it is one of the cases; else empty.
[[nodiscard]] std::string hintForCase(ShellProperty const& property,
                                      Catalogue const& catalogue,
                                      std::string_view name);

/// @param property A property whose type is not `str`.
/// @param catalogue Has the cases of its type.
/// @param value A text that is assigned to it, as in `Prompt.layout <- "two-line"`.
/// @return What to write instead, or which cases there are; empty if there is no suggestion.
[[nodiscard]] std::string hintForText(ShellProperty const& property,
                                      Catalogue const& catalogue,
                                      syntax::Expr const& value);

/// @param property A property that is used under its former name.
/// @param catalogue Has the cases of its type.
/// @param value What is assigned to it; null if it is read.
/// @param access What the file that uses it can do with properties.
/// @return What to write instead: the whole assignment, or only the name if the value is not a plain one.
[[nodiscard]] std::string hintForFormerName(ShellProperty const& property,
                                            Catalogue const& catalogue,
                                            syntax::Expr const* value,
                                            PropertyAccess access);

} // namespace endo::frontend
