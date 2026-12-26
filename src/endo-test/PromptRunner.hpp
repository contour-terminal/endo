// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "TestExecutor.hpp"
#include "TestFileParser.hpp"

namespace endo::test
{

/// Runs a test of the mode `prompt`: its lines are typed into a session of the prompt on Isoline, on a
/// terminal of its own. `# session-separator:` separates the lines that are entered one after the other. It
/// gets its own environment variables, and a working directory with the auxiliary files.
///
/// Nothing of the prompt itself is drawn, so the output is what the lines print.
/// @param testFile The test.
/// @param memory Where the lines keep their values.
/// @return The result.
[[nodiscard]] TestResult runAtPrompt(TestFile const& testFile,
                                     codegen::ValueMemory memory = codegen::ValueMemory::Collected);

} // namespace endo::test
