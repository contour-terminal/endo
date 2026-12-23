// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/FileSystem.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <commands/CommandError.hpp>

namespace endo::commands
{

/// What separates the parts of a path.
enum class PathStyle : uint8_t
{
    Posix,   ///< Only `/`.
    Windows, ///< Both `/` and `\`.
};

/// The style of the system this runs on.
inline constexpr auto NativePathStyle =
    std::filesystem::path::preferred_separator == '/' ? PathStyle::Posix : PathStyle::Windows;

/// Finds the files that a pattern such as `src/*.c` matches.
///
/// `*` matches any text, `?` one character, `[a-z]` one of a set and `[!a-z]` one outside of it, and a `]`
/// that comes first belongs to the set. `[^ab]` means the same as `[!ab]`, never "`^`, `a` or `b`". None of
/// them matches a separator, or a `.` at the start of a name. A part of the path is recursive only if it is
/// exactly `**`: then it matches any number of directories, without following symbolic links, and at the end
/// of the pattern everything below. `***` and more mean the same as `*`, and go into no directory. `\` makes
/// the next character ordinary, with PathStyle::Windows only in front of `*`, `?`, `[`, `]` and `\`. A `[`
/// that starts no set in the same part is ordinary. An ordinary character that separates parts still does so.
/// @param pattern The pattern, in UTF-8.
/// @param fileSystem Where to look.
/// @param workingDirectory Where a relative pattern starts; an absolute path.
/// @param style How @p pattern is written.
/// @param stop Whether to end the search; must not be empty. Asked before each directory is read, and now and
///             then between the entries of a large one.
/// @return The paths, at least one, sorted by their bytes, and each file once. They have the separators of
/// the
///         pattern, or `/` where it has none. One that starts with `-` gets a `./` in front. A name that is
///         not UTF-8 is returned as it is, so the path is not UTF-8 either. An error if nothing matches, the
///         pattern is not valid, or a directory to search cannot be read; its message can have the name of
///         the directory in it, which need not be UTF-8. Stopped if @p stop said so.
[[nodiscard]] std::expected<std::vector<std::string>, std::variant<CommandError, Stopped>> expand(
    std::string_view pattern,
    core::platform::FileSystem const& fileSystem,
    std::filesystem::path const& workingDirectory,
    PathStyle style,
    std::function<bool()> const& stop);

/// A path as whoever lists it reads it: only its last part can be a pattern.
struct ListedPath
{
    std::string path; ///< The path without each `\` that makes a character ordinary.
    /// Whether a name is one that the last part stands for, if it has a `*`, `?` or `[…]` without a `\` in
    /// front; otherwise empty, and path names a file or directory. Unlike in expand(), a name that starts
    /// with `.` needs no `.` in the pattern.
    std::function<bool(std::string_view)> matches;
    /// What a message that nothing is there has to add, for a `\` of PathStyle::Windows that may have been
    /// meant as a separator; often empty.
    std::string_view hint;
};

/// Reads a path that is written like a pattern of expand(), for listing what it names.
///
/// With PathStyle::Windows, a path that starts with exactly two `\` and has a single `\` or `/` as the next
/// separator is a network path as it is written: no `\` in it makes a character ordinary. What quote() makes
/// of one starts with four.
/// @param path The path, in UTF-8.
/// @param style How it is written.
/// @return The path, or what is wrong with the pattern in its last part.
[[nodiscard]] std::expected<ListedPath, std::string> readListedPath(std::string_view path, PathStyle style);

/// Makes a text ordinary within a pattern.
/// @param text The text.
/// @return It with a `\` in front of each `*`, `?`, `[`, `]` and `\`.
[[nodiscard]] std::string quote(std::string_view text);

} // namespace endo::commands
