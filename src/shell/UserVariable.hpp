// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Environment.hpp>
#include <core/platform/Types.hpp>

#include <string>
#include <string_view>

namespace endo
{

/// @param environment Tells whether endo runs in tmux.
/// @param name The name of a variable of the terminal, as `set-user-var` allows it.
/// @param value Its value.
/// @return What tells the terminal the variable, wrapped in tmux so that it gets through.
[[nodiscard]] std::string userVariableText(core::Environment const& environment,
                                           std::string_view name,
                                           std::string_view value);

/// Tells the terminal a variable, for programs that run without a shell. Writes nothing if @p output is no
/// terminal, or is not read any more.
/// @param output The standard output.
/// @param environment See userVariableText().
/// @param name See there.
/// @param value See there.
void writeUserVariable(core::platform::NativeHandle output,
                       core::Environment const& environment,
                       std::string_view name,
                       std::string_view value);

} // namespace endo
