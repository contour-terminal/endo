// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <vector>

#include <runtime/HostFunctions.hpp>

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

/// The host functions for floats. There is one for each width, whose name ends in `_f32` or `_f64`; below,
/// `f` stands for that type.
///
/// - `mod (f, f) -> f` is the remainder with the sign of the left operand.
/// - `pow (f, f) -> f` is the power.
/// - `format (f, buffer (ref array)) -> i32` writes floatText() into the start of an array of i8, which has
///   to be long enough, and returns its length.
/// @return Them.
[[nodiscard]] std::vector<HostFunction> floatFunctions();

} // namespace endo::runtime
