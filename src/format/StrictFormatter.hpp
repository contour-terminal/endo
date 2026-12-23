// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <string>
#include <string_view>

#include <format/FormatConfig.hpp>
#include <format/Formatted.hpp>

/// The formatter of the strict language. It works on the syntax tree of src/frontend and does not depend on
/// CoreVM.
namespace endo::format
{

/// Formats a file of the strict language.
///
/// The result is read again and compared with the source. It has the same syntax tree and the same comments,
/// so formatting cannot change what a program means: a statement for which that does not hold stays as
/// written, and is named in Formatted::faults.
/// @param source The text of the file.
/// @param fileName Its name, for messages.
/// @param config How to format.
/// @return The formatted file. Otherwise the messages about the mistakes of the file, each ending with a line
///         feed.
[[nodiscard]] std::expected<Formatted, std::string> formatStrict(std::string_view source,
                                                                 std::string_view fileName,
                                                                 FormatConfig const& config = {});

} // namespace endo::format
