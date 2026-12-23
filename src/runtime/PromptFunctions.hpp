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
/// - `prompt_set_function (name (ref array), function (ref struct))` sets a property to a function value.
/// - `prompt_show_text (text (ref array))` and `prompt_show_markdown (text (ref array))` show a value.
/// - `prompt_shows_tables () -> i32` is 1 if somebody shows tables; else lists are shown as text.
/// - `prompt_show_table (module i32, table i32, cells (ref array), files (ref null struct),
///   phase i32) -> i32` shows a codegen::TableDescription, and returns an InterruptAnswer. The cells are
///   strings, row by row, and the files the list of `FileInfo`.
/// - `prompt_format_cell (f64) -> (ref array)` formats a float for a table.
/// @return Them.
[[nodiscard]] std::vector<HostFunction> promptFunctions();

} // namespace endo::runtime
