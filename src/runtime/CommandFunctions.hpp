// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <vector>

#include <runtime/HostFunctions.hpp>

namespace endo::runtime
{

/// The host functions that run commands, and the built-in functions that belong to them:
///
/// - `run_command (module i32, command i32, operands (ref array), phase i32) -> (i32, i64, (ref array), i32)`
///   runs a codegen::CommandDescription and waits for it. The results are 1 if it failed, else 0; the code
///   and the message of the `Error`, or 0 and the captured output; and an InterruptAnswer.
/// - `command_text (function i32, text (ref array)) -> (ref array)` computes a CommandFunction.
/// @return Them.
[[nodiscard]] std::vector<HostFunction> commandFunctions();

} // namespace endo::runtime
