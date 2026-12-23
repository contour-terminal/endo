// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/FileSystem.hpp>
#include <core/platform/GlobMatch.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <commands/GlobText.hpp>

namespace endo
{

/// Expands a glob pattern to matching file paths. Returns empty if no matches.
///
/// Enumerates @p fileSystem rather than the real filesystem: a shell told to operate on an injected
/// filesystem must expand `*.txt` against the same one it will then act on, or it deletes
/// files it never listed.
///
/// @param fileSystem Filesystem to enumerate.
/// @param pattern The glob pattern.
/// @return Matching paths, or empty when nothing matches.
[[nodiscard]] std::vector<std::string> expandGlobPattern(core::platform::FileSystem const& fileSystem,
                                                         std::string_view pattern);

/// Expands a recursive glob pattern (containing **) to matching file paths.
/// @param fileSystem Filesystem to enumerate.
/// @param pattern The glob pattern.
/// @return Matching paths, or empty when nothing matches.
[[nodiscard]] std::vector<std::string> expandRecursiveGlob(core::platform::FileSystem const& fileSystem,
                                                           std::string_view pattern);

using commands::globMatch;

/// Finds all prefix lengths of text that match the pattern.
[[nodiscard]] std::vector<size_t> findPrefixMatches(std::string_view text, std::string_view pattern);

/// Finds all suffix start positions of text that match the pattern.
[[nodiscard]] std::vector<size_t> findSuffixMatches(std::string_view text, std::string_view pattern);

/// Finds the length of the first match of the pattern at the start of text.
[[nodiscard]] std::optional<size_t> findPatternMatchLength(std::string_view text, std::string_view pattern);

} // namespace endo
