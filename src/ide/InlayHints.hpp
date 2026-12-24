// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <vector>

#include <frontend/Analysis.hpp>

namespace endo::ide
{

/// A type that is not written in the source.
struct TypeHint
{
    frontend::SourcePosition position; ///< The place where it could be written.
    std::string type;                  ///< The type.
};

/// Finds the types that a reader does not see: of values, parameters, the variables of loops, and what
/// functions give.
/// @param analysis A source.
/// @param range The part of the source to look at.
/// @return The types that are known, in the order of their places.
[[nodiscard]] std::vector<TypeHint> typeHintsIn(frontend::Analysis const& analysis,
                                                frontend::SourceRange const& range);

} // namespace endo::ide
