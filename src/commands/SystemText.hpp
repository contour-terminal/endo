// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/WorkingDirectory.hpp>

#include <cstddef>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

/// Text from and for the operating system, which does not promise UTF-8.
namespace endo::commands
{

/// @param text Any bytes.
/// @return How many of them, from the start, are characters in UTF-8: all of them, or up to the first wrong
/// one.
[[nodiscard]] std::size_t validUtf8Size(std::string_view text);

/// @param text Any bytes.
/// @return Whether they are UTF-8.
[[nodiscard]] bool isValidUtf8(std::string_view text);

/// @param text Any bytes.
/// @return Them with U+FFFD in place of each byte that is not part of a character in UTF-8.
[[nodiscard]] std::string toValidUtf8(std::string text);

/// @param text A path.
/// @return It for the system, or nothing if the system cannot express it, as with the code point 0 in it.
[[nodiscard]] std::optional<std::filesystem::path> toSystemPath(std::string_view text);

/// @param path A path from the system.
/// @return Its text in UTF-8, with U+FFFD for each wrong byte.
[[nodiscard]] std::string fromSystemPath(std::filesystem::path const& path);

/// @param directory Knows the working directory.
/// @return The working directory, or why there is none: it can be deleted while it is in use.
[[nodiscard]] std::expected<std::filesystem::path, std::string> currentDirectory(
    core::platform::WorkingDirectory const& directory);

} // namespace endo::commands
