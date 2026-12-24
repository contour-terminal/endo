// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <frontend/Analysis.hpp>

namespace endo::ide
{

/// What the source says about something that it defines, besides its type.
struct Documentation
{
    std::string text; ///< The lines that begin with `///` directly above it, without that; empty if none.
    /// The effects that stand behind its `uses`, as `console`. Those that are not written are not known.
    std::vector<std::string> effects;
    std::string declaration; ///< Of a type: its whole declaration as written.
    /// Of a function: the names of its parameters, an empty one for `()` or a pattern, or if none is written.
    std::vector<std::string> parameters {};
};

/// @param analysis A source.
/// @param symbol One of its symbols.
/// @return What is written about it, in this file, in another one or in the library of built-in functions.
[[nodiscard]] Documentation documentationOf(frontend::Analysis const& analysis,
                                            frontend::Symbol const& symbol);

/// @param name A built-in function or value with its module, as in `Option.map`.
/// @return What the library says about it.
[[nodiscard]] Documentation const& documentationOfBuiltin(std::string_view name);

/// @param name A built-in type.
/// @return What the library says about it; nothing for a type of the language such as `i64`.
[[nodiscard]] Documentation const& documentationOfBuiltinType(std::string_view name);

} // namespace endo::ide
