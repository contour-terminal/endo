// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/FileSystem.hpp>

#include <span>
#include <string_view>

namespace endo::format
{

/// Runs the `endo format` subcommand.
///
/// Formats Endo source files according to the project's formatting conventions.
///
/// Options:
/// - `--check`: Check if files are formatted without modifying them (exit 1 if not).
/// - `--diff`: Show the diff between original and formatted output.
/// - `--stdout`: Print formatted output to stdout instead of writing in-place.
/// - `--config PATH`: Use a specific `.endo-format` config file.
///
/// @param args Arguments after `endo format` (file paths and options).
/// A file is written beside itself and then put in its place, so it is the old or the new one, never a part
/// of either.
/// @param files Where the files are.
/// @return 0 on success, 1 on failure or check mismatch.
int runFormatCommand(std::span<char const* const> args, core::platform::FileSystem const& files);

} // namespace endo::format
