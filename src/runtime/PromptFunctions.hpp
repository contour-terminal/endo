// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <vector>

#include <runtime/HostFunctions.hpp>

namespace endo::runtime
{

/// The host functions behind the built-ins of the prompt. A name is an array of i8, and a kind a
/// PropertyNumber, which says what the i64 stands for:
///
/// - `prompt_last_exit_code () -> i64` is `$?`.
/// - `prompt_set_number (name (ref array), kind i32, value i64)` and
///   `prompt_set_text (name (ref array), value (ref array))` set a property of the shell.
/// - `prompt_get_number (name (ref array), kind i32) -> i64` and
///   `prompt_get_text (name (ref array)) -> (ref array)` read one.
/// @return Them.
[[nodiscard]] std::vector<HostFunction> promptFunctions();

} // namespace endo::runtime
