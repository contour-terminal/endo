// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <vector>

#include <runtime/HostFunctions.hpp>

namespace endo::runtime
{

/// The host functions for unlimited integers, which runtime.wat turns into those that generated code calls.
///
/// A number is passed as `sign i32, digits (ref array)`: a bigint::Sign and the magnitude in base 2^32, least
/// significant digit first, as an array of i32. Below, `n` stands for these two. Results have an array of the
/// type `(array (mut i32))`.
///
/// Those that can take long have an InterruptPhase as their first parameter, ask for Ctrl-C in it, and have
/// an InterruptAnswer as their last result: what the program still has to do. If that is neither GoOn nor
/// StopAfterCleanup, the other results mean nothing.
///
/// - `bigint_add`, `_subtract`, `_multiply`, `_divide`, `_remainder` and `_power`
///   `(phase i32, n, n) -> (digits (ref array), sign i32, answer i32)`.
/// - `bigint_to_text (phase i32, n) -> (text (ref array), answer i32)`; the text is of the type
///   `(array (mut i8))`.
/// - `bigint_to_f32 (n) -> f32` and `bigint_to_f64 (n) -> f64` round to the nearest.
/// - `bigint_from_f64 (f64) -> (digits (ref array), sign i32)` drops the fraction; the number is finite.
///
/// A result of more than bigint::MaxDigits digits ends the program as out of memory.
/// @return Them.
[[nodiscard]] std::vector<HostFunction> bigintFunctions();

} // namespace endo::runtime
