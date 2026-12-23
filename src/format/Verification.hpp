// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <expected>
#include <functional>
#include <set>
#include <string>
#include <string_view>

#include <format/Formatted.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::format
{

/// Writes a file with the statements of the top level that have these indices as they are in the source.
using Render = std::function<std::string(std::set<std::size_t> const& kept)>;

/// Reads again what a formatter has written and compares it with the source. A statement of the top level
/// that reads differently, or lost a comment, is written as it is in the source, and reported.
/// @param source The text of the file.
/// @param fileName Its name, for messages.
/// @param file Its syntax tree, without errors.
/// @param render The formatter.
/// @return The result. If it cannot be made to read like the source, the message that says so, which ends
///         with a line feed.
[[nodiscard]] std::expected<Formatted, std::string> verified(std::string_view source,
                                                             std::string_view fileName,
                                                             frontend::syntax::File const& file,
                                                             Render const& render);

} // namespace endo::format
