// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <vector>

#include <runtime/FloatText.hpp>
#include <runtime/HostFunctions.hpp>

namespace endo::runtime
{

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
