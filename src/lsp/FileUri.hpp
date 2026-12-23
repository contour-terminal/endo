// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <filesystem>
#include <string_view>

namespace endo::lsp
{

// This belongs into core-cpp, beside core::platform::fileUri(), which is the other direction. It goes from
// here once that has it.

/// @param uri A URI.
/// @return The path of the file; empty if it names no file, as `untitled:Untitled-1`.
[[nodiscard]] std::filesystem::path pathFromUri(std::string_view uri);

} // namespace endo::lsp
