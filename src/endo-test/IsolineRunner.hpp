// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "TestExecutor.hpp"
#include "TestFileParser.hpp"

namespace endo::test
{

/// Checks and runs a test in the strict language on Isoline. It gets its own environment variables, an empty
/// working directory that is deleted afterwards, and the files of this computer.
///
/// The whole file is the program: the directives are comments, so messages name the lines of the file.
/// @param testFile The test.
/// @return The result. The test is skipped, with every reason, if the program or a directive is not supported
///         yet. If an error is expected, only the front end can give it, and only an error of the source
///         counts.
[[nodiscard]] TestResult runOnIsoline(TestFile const& testFile);

} // namespace endo::test
