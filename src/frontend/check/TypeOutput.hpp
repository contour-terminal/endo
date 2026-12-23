// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <frontend/check/Inference.hpp>
#include <frontend/check/Inferrer.hpp>
#include <frontend/check/TypeErrors.hpp>
#include <frontend/check/Unifier.hpp>

namespace endo::frontend
{

/// Writes the types of a file in their final form. A type that is still not known is an error.
/// @param file The file; receives the types.
/// @param types What the Inferrer found.
/// @param declared The types with a name.
/// @param unifier Has these types.
/// @param errors Receives the errors.
void writeTypes(TypedFile& file,
                InferredTypes const& types,
                DeclaredTypes const& declared,
                Unifier& unifier,
                TypeErrors& errors);

} // namespace endo::frontend
