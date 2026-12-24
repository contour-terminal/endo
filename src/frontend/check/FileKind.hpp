// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include <frontend/catalogue/ShellProperties.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

/// What the names of files with Endo source end with.
inline constexpr auto EndoExtension = std::string_view { ".endo" };

/// What the names of files end with that describe a module.
inline constexpr auto InterfaceExtension = std::string_view { ".endoi" };

/// @param module The name of a module, `Tools.Text`.
/// @return Its file for a message, `Tools/Text.endo`.
[[nodiscard]] std::string fileOfModule(std::string_view module);

/// Tells from the name of a file how it is used:
/// - Module: `Name.endo`, where `Name` can be a name in a program and starts with a capital letter.
/// - Session: `init.endo`, `.local-env.endo`, and every file in a folder `completers` that is no module.
/// - Script: any other file.
/// @param path The path of the file. A folder that it does not name is not known here, so for the files in
///             `completers` it has to name that.
/// @return The kind. The file need not exist.
[[nodiscard]] typedtree::FileKind fileKindOf(std::filesystem::path const& path);

/// Tells from the name of a file what it can do with the properties of the shell.
/// @param path The path of the file, see fileKindOf().
/// @return ReadOnly for a completer, Full for the other session files, and None for all others.
[[nodiscard]] PropertyAccess propertyAccessOf(std::filesystem::path const& path);

/// Whether a file can run others with `source` and `.`, in its top-level code.
enum class SourceAccess : uint8_t
{
    Refused, ///< A directory config, a completer, and everything that is no session file.
    Allowed, ///< `init.endo`, and a file that `source` runs.
};

/// What a file can do with the shell.
struct FileAccess
{
    PropertyAccess properties {}; ///< What it can do with the properties.
    SourceAccess sources {};      ///< Whether it can run other files.
};

/// Tells from the name of a file what it can do with the shell. Whoever runs it can know better: `source`
/// runs a file of any name.
[[nodiscard]] FileAccess fileAccessOf(std::filesystem::path const& path);

} // namespace endo::frontend
