// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file InteractiveCommand.hpp
/// `endo --engine=isoline` without a file.

namespace endo::interactive
{

/// Runs the interactive shell on Isoline on the terminal of this process.
/// @return The exit code of the shell; 1 if there is no terminal or if programs cannot be run here.
[[nodiscard]] int runInteractive();

} // namespace endo::interactive
