// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <string>
#include <string_view>

#include <format/FormatConfig.hpp>

/// The formatter of the strict language. It works on the syntax tree of src/frontend and does not depend on
/// CoreVM.
namespace endo::format
{

/// Formats a file of the strict language.
///
/// The result is read again and compared with the source. It is returned only if it has the same syntax tree
/// and the same comments, so formatting cannot change what a program means.
/// @param source The text of the file.
/// @param fileName Its name, for messages.
/// @param config How to format.
/// @return The formatted text. Otherwise the messages about the mistakes of the file, each ending with a line
///         feed.
[[nodiscard]] std::expected<std::string, std::string> formatStrict(std::string_view source,
                                                                   std::string_view fileName,
                                                                   FormatConfig const& config = {});

} // namespace endo::format
