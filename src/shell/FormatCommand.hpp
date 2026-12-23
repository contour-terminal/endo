// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/FileSystem.hpp>

#include <expected>
#include <functional>
#include <span>
#include <string>
#include <string_view>

#include <format/FormatConfig.hpp>
#include <format/Formatted.hpp>

namespace endo::format
{

/// Formats the text of one file: the result, or the message that says why there is none, which ends with a
/// line feed. The second argument is the name of the file.
using SourceFormat = std::function<std::expected<Formatted, std::string>(
    std::string_view, std::string_view, FormatConfig const&)>;

/// Runs the `endo format` subcommand.
///
/// Formats Endo source files according to the project's formatting conventions.
///
/// Options:
/// - `--check`: Check if files are formatted without modifying them (exit 1 if not).
/// - `--diff`: Show the diff between original and formatted output.
/// - `--stdout`: Print formatted output to stdout instead of writing in-place.
/// - `--config PATH`: Use a specific `.endo-format` config file.
/// - `--engine=isoline`: Format the strict language.
///
/// @param args Arguments after `endo format` (file paths and options).
/// A file is written beside itself and then put in its place, so it is the old or the new one, never a part
/// of either.
/// @param files Where the files are.
/// @param strict The formatter of the strict language; empty in a build without the engine for it.
/// @return 0 on success, 1 on failure or check mismatch.
int runFormatCommand(std::span<char const* const> args,
                     core::platform::FileSystem const& files,
                     SourceFormat const& strict = {});

} // namespace endo::format
