// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>

namespace endo::runtime
{

/// A float as programs print it: with the fewest digits that read back equal, as docs/internals/typed-tree.md
/// says under "Printing".
/// @param value The number.
/// @return Its text, at most 32 bytes.
[[nodiscard]] std::string floatText(float value);

/// As above, for an `f64`.
/// @param value The number.
/// @return Its text, at most 32 bytes.
[[nodiscard]] std::string floatText(double value);

} // namespace endo::runtime
