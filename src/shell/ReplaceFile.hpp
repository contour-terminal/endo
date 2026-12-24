// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/FileSystem.hpp>

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>

namespace endo
{

/// Replaces the content of a file. The new content is written beside it and then put in its place, so that it
/// is the old or the new one, never a part of either. On any failure the file stays as it was. Its
/// permissions stay, and a link stays one: what it points at is replaced. A read-only file is not replaced.
/// @param files Where the file is.
/// @param path The file, which exists.
/// @param content All that it is to have.
/// @return Nothing, or why the file was not replaced.
[[nodiscard]] std::expected<void, std::string> replaceContent(core::platform::FileSystem const& files,
                                                              std::filesystem::path const& path,
                                                              std::string_view content);

} // namespace endo
