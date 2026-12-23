// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file CommandLine.hpp
/// @brief Windows command lines, in UTF-8. Free of the Windows API, so that every platform can test it.

#include <core/platform/PlatformError.hpp>

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>

namespace endo::platform
{

/// Which program reads a command line.
enum class CommandLineReader : std::uint8_t
{
    Program,          ///< The program itself.
    CommandProcessor, ///< `cmd.exe`, which runs batch files and has rules of its own.
};

/// A command line, and who it is for.
struct CommandLine
{
    std::string text;                                      ///< In UTF-8.
    CommandLineReader reader = CommandLineReader::Program; ///< Which program has to be started.
};

/// @param program The absolute path of a file, normalized by Windows, which also runs `C:\x.bat\.` as a batch
///                file. This only looks at the end.
/// @return Whether Windows takes it for a batch file. It ignores dots and spaces at the end of a name.
[[nodiscard]] bool isBatchFile(std::string_view program);

/// @brief Quotes one argument for a Windows command line, so that the C runtime's parser (and
///        `CommandLineToArgvW`) reads it back unchanged.
///
/// Only spaces, tabs and quotes need it, and backslashes only where they precede a quote. No shell
/// is involved, so `&`, `|`, `;` and `%` are ordinary characters here. Not for a batch file.
/// @param arg The argument, as the program should receive it.
/// @return The argument as it is written on the command line.
[[nodiscard]] auto quoteArgument(std::string_view arg) -> std::string;

/// @brief Builds the command line for a program and its arguments.
///
/// A batch file is run by `cmd.exe`, in whose hands characters such as `&` and `%` in an argument could start
/// other programs. It is therefore called explicitly, with everything quoted that is not known to be
/// harmless, as Rust's standard library does since CVE-2024-24576.
/// @param program The file, as its `argv[0]`. Its name decides whether it is a batch file.
/// @param arguments The arguments after it.
/// @return The command line, or @c PlatformError::InvalidArgument if an argument cannot be passed: one with
///         the code point 0, or for a batch file one with a line break.
[[nodiscard]] auto buildCommandLine(std::string_view program, std::span<std::string const> arguments)
    -> std::expected<CommandLine, core::platform::PlatformError>;

} // namespace endo::platform
