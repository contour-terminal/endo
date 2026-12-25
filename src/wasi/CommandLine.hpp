// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file CommandLine.hpp
/// What stands behind `endo wasm`.

#include <array>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <variant>

#include <isoline/cli/VerbArguments.hpp>

namespace endo::wasi
{

/// The options that let a program do more than it may without them. They are those of Isoline's own `run`,
/// with the same meaning and help. To offer another one, add it here.
inline constexpr auto GrantOptions = std::to_array<isoline::cli::VerbOption>({
    isoline::cli::VerbOption::Directory,
    isoline::cli::VerbOption::ReadOnlyDirectory,
    isoline::cli::VerbOption::Environment,
    isoline::cli::VerbOption::WorkingDirectory,
    isoline::cli::VerbOption::AllowLookup,
    isoline::cli::VerbOption::AllowConnect,
    isoline::cli::VerbOption::AllowBind,
    isoline::cli::VerbOption::AllowListen,
    isoline::cli::VerbOption::InheritNetwork,
});

/// Somebody asked for the help.
struct ShowHelp
{
    /// All are equal.
    [[nodiscard]] bool operator==(ShowHelp const&) const = default;
};

/// A program has to run: the file, what is granted, and its arguments.
struct RunFile
{
    isoline::cli::VerbArguments arguments; ///< As Isoline's `run` takes them, with nothing but grants.
};

/// What a command line asks for.
using Request = std::variant<ShowHelp, RunFile>;

/// Reads `run [OPTION...] [--] FILE [ARGUMENT...]`. The options end with the file: all that follows it
/// belongs to the program, whatever it looks like.
/// @param words What stands behind `endo wasm`.
/// @return What to do, or what is wrong.
[[nodiscard]] std::expected<Request, std::string> parseCommandLine(std::span<char const* const> words);

/// @return What `endo wasm --help` prints.
[[nodiscard]] std::string helpText();

} // namespace endo::wasi
