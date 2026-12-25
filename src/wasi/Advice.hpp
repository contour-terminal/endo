// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file Advice.hpp
/// What to tell somebody whose WebAssembly program did not do what they wanted.

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/cli/VerbArguments.hpp>

namespace endo::wasi
{

/// Tells whether a file was made for a version of WASI that Isoline does not have.
/// @param bytes The file.
/// @return Which one, with the name that compilers give it, or nothing: it is for another one, for none, or
///         damaged.
[[nodiscard]] std::optional<std::string_view> unsupportedWasi(std::span<std::byte const> bytes);

/// Finds what a program has asked for although nothing of the kind was granted.
/// @param arguments What was granted.
/// @param calls The functions of WASI that the program called, one on each line, as Isoline lists them.
/// @return For each kind a sentence that says how to grant it, without a line break.
[[nodiscard]] std::vector<std::string> missingGrants(isoline::cli::VerbArguments const& arguments,
                                                     std::string_view calls);

} // namespace endo::wasi
