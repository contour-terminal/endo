// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <filesystem>
#include <vector>

/// @file DebugCommand.hpp
/// What `endo --dap` does.

namespace endo::engine
{

/// Lets an editor debug one program, by the Debug Adapter Protocol over standard input and output. Nothing
/// else gets to standard output meanwhile.
/// @param moduleFolders The folders where imports are looked for after that of the program.
/// @return The exit code: 0 once the editor has gone, however its program ended.
[[nodiscard]] int runDebugAdapter(std::vector<std::filesystem::path> moduleFolders);

} // namespace endo::engine
