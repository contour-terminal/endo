// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <span>
#include <string>
#include <vector>

#include <platform/Process.hpp>

namespace endo::platform
{

/// Whether environment variable names compare case-sensitively (POSIX) or not (Windows).
enum class EnvNameCase
{
    Sensitive,
    Insensitive,
};

/// Merges an environment overlay into a base environment.
///
/// Base entries whose name is overridden by the overlay are dropped; overlay entries are
/// appended in overlay order with their values verbatim. Base entries starting with `=`
/// (Windows per-drive working directories such as `=C:=C:\x`) are kept untouched. With
/// @ref EnvNameCase::Insensitive the result is sorted case-insensitively by name, as a
/// Windows environment block requires; otherwise the order is preserved.
///
/// @param base Entries of the form `NAME=value`.
/// @param overlay Name/value pairs overriding or extending @p base.
/// @param nameCase How names are compared.
/// @return The merged entries of the form `NAME=value`.
[[nodiscard]] std::vector<std::string> mergeEnvironment(std::span<std::string const> base,
                                                        EnvironmentOverlay const& overlay,
                                                        EnvNameCase nameCase);

} // namespace endo::platform
