// SPDX-License-Identifier: Apache-2.0
#include "TestExecutor.hpp"

#include <format>

#include "IsolineRunner.hpp"
#include "PromptRunner.hpp"

namespace endo::test
{

TestResult TestExecutor::run(TestFile const& testFile, codegen::ValueMemory memory)
{
    if (testFile.skipReason)
        return { .testFile = &testFile,
                 .outcome = TestOutcome::Skip,
                 .skipReasons = { *testFile.skipReason } };
    if (testFile.unknownMode)
        return { .testFile = &testFile,
                 .outcome = TestOutcome::Fail,
                 .failureMessage = std::format("There is no mode \"{}\"", *testFile.unknownMode) };
    switch (testFile.mode)
    {
        case TestMode::Isoline: return runOnIsoline(testFile, frontend::DefaultEffectChecks, memory);
        case TestMode::Prompt: break;
    }
    return runAtPrompt(testFile, memory);
}

} // namespace endo::test
