// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Environment.hpp>

#include <filesystem>
#include <vector>

namespace endo
{

/// @return The folder of the modules that come with Endo: `share/endo/...` beside the folder of the program.
///         Empty if nobody knows where the program is. It need not exist.
[[nodiscard]] std::filesystem::path shippedModuleFolder();

/// The one place that knows where modules are looked for. The folder of the importing file comes before all
/// of these, and is no matter of this list.
/// @param first       The folders of `--module-path`.
/// @param environment Tells where the user's configuration is.
/// @param shipped     The folder of the modules that come with Endo; empty if there is none.
/// @return Those of `--module-path`, then the user's own, then the shipped one. They need not exist.
[[nodiscard]] std::vector<std::filesystem::path> moduleFolders(
    std::vector<std::filesystem::path> first,
    core::Environment const& environment,
    std::filesystem::path const& shipped = shippedModuleFolder());

} // namespace endo
