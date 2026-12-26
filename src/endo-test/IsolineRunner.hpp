// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <filesystem>
#include <string>

#include "TestExecutor.hpp"
#include "TestFileParser.hpp"
#include <codegen/Compiler.hpp>
#include <frontend/check/EffectRules.hpp>

namespace endo::test
{

/// Checks and runs a test in the strict language on Isoline. It gets its own environment variables, an empty
/// working directory that is deleted afterwards, and the files of this computer.
///
/// The whole file is the program: the directives are comments, so messages name the lines of the file.
/// @param testFile The test.
/// @param effects Whether effects and endings are checked.
/// @param memory Where the program keeps its values.
/// @return The result. The test is skipped, with every reason, if the program or a directive is not supported
///         yet. If an error is expected, only the front end can give it, and only an error of the source
///         counts.
[[nodiscard]] TestResult runOnIsoline(TestFile const& testFile,
                                      frontend::EffectChecks effects = frontend::DefaultEffectChecks,
                                      codegen::ValueMemory memory = codegen::ValueMemory::Collected);

/// @return Whether this build has an endo for tests with `# needs-endo`: not without its future runtime, and
/// not on Windows, where nothing can stand in for it.
[[nodiscard]] bool hasTestedEndo() noexcept;

/// Makes a folder whose `endo` runs a script with the endo of this build, not with one that happens to be
/// installed.
/// @param parent The directory in which the folder is made.
/// @return The folder, or why it cannot be made.
[[nodiscard]] std::expected<std::filesystem::path, std::string> makeEndoFolder(
    std::filesystem::path const& parent);

} // namespace endo::test
