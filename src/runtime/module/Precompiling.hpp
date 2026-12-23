// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file Precompiling.hpp
/// What the build tools share that compile WebAssembly modules to machine code and write it as C++ source:
/// endo-precompile and endo-precompile-library.

#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <runtime/RuntimeModule.hpp>

namespace endo::runtime
{

/// Why there is no code.
struct NoCode
{
    Precompilation reason; ///< What the generated source says.
    std::string message;   ///< What the warning says.
};

/// Compiles a module for the machine that this runs on. The same module gives the same bytes every time.
/// @param module The WebAssembly module.
/// @return The object, in the form that Isoline loads; or why there is none.
[[nodiscard]] std::expected<std::vector<std::byte>, NoCode> precompile(std::span<std::byte const> module);

/// Writes bytes as C++ source: as numbers of eight bytes, which compile much faster than single ones.
/// @param name The name of the constant.
/// @param bytes The bytes; may be empty.
/// @return The definition of a constant `std::array<std::uint64_t, N>`, which holds the bytes and has zeros
///         behind them. It has at least one number.
[[nodiscard]] std::string numbersWith(std::string_view name, std::span<std::byte const> bytes);

} // namespace endo::runtime
