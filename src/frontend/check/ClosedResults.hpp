// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include <frontend/check/Inference.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

/// The names of values that are closed at the end of a block or arm, by the locals of the source. Each has
/// the name that a message uses for the value.
using ClosedNames = std::unordered_map<typedtree::LocalId, std::string>;

/// A place where a closed value is given out.
struct ClosedResult
{
    SourceRange range; ///< Where the value is named.
    std::string name;  ///< What a message calls it.
};

/// Finds the values that a block or arm closes and still gives to what is around it: as its result, alone or
/// in a case, tuple, record or list, or in an `Error` that a `?` passes on. What a function computes from
/// such a value does not count.
/// @param file The file of the expression.
/// @param expr The block, or the body of the arm.
/// @param closed What is closed at its end.
/// @return The places, each once for each way in which it was found.
[[nodiscard]] std::vector<ClosedResult> closedResultsOf(TypedFile const& file,
                                                        syntax::Expr const& expr,
                                                        ClosedNames const& closed);

} // namespace endo::frontend
