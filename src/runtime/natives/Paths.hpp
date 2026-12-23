// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

/// The functions for paths only look at the text of a path, not at the files.
namespace endo::runtime::natives
{

/// How a system writes paths.
enum class PathStyle : uint8_t
{
    Posix,   ///< `/a/b`
    Windows, ///< `C:\a\b` or `\\server\share\a\b`; a `/` separates as well, but is not written.
};

/// @param style How paths are written.
/// @param first Where to start; may be empty.
/// @param second A path as seen from there.
/// @return Both as one path: @p second if it is absolute or has a drive, or if @p first is empty.
[[nodiscard]] std::string pathJoin(PathStyle style, std::string_view first, std::string_view second);

/// @param style How paths are written.
/// @param path A path. Separators at its end do not count.
/// @return It without its last part: empty if it has only one, and the root for the root.
[[nodiscard]] std::string pathDirname(PathStyle style, std::string_view path);

/// @param style How paths are written.
/// @param path A path. Separators at its end do not count.
/// @return Its last part, or an empty text if it has none.
[[nodiscard]] std::string pathBasename(PathStyle style, std::string_view path);

/// @param style How paths are written.
/// @param path A path.
/// @return It without `.`, repeated separators, and `..` behind a name. On Windows, `.\` is put in front
///         where the rest would start with a drive.
[[nodiscard]] std::string pathNormalize(PathStyle style, std::string_view path);

/// @param style How paths are written.
/// @param path A path.
/// @return Whether it starts at the root, on Windows with a drive or a server in front.
[[nodiscard]] bool pathIsAbsolute(PathStyle style, std::string_view path);

/// @param style How paths are written.
/// @return What stands between the parts of a path.
[[nodiscard]] std::string_view pathSeparator(PathStyle style);

/// @param style How paths are written.
/// @return What stands between the paths in `PATH`.
[[nodiscard]] std::string_view pathDelimiter(PathStyle style);

} // namespace endo::runtime::natives
