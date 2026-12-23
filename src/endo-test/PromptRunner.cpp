// SPDX-License-Identifier: Apache-2.0
#include "PromptRunner.hpp"

#if defined(ENDO_ISOLINE_SHELL) && ENDO_ISOLINE_SHELL

    #include <shell/TTY.hpp>
    #include <shell/engine/ProcessHost.hpp>
    #include <shell/interactive/PromptSession.hpp>

    #include <core/platform/NativeFileSystem.hpp>
    #include <core/platform/WorkingDirectory.hpp>
    #include <core/platform/testing/TestProcessEnvironment.hpp>
    #include <core/testing/ScopedTempDir.hpp>
    #include <core/testing/ScopedWorkingDirectory.hpp>

    #include <algorithm>
    #include <chrono>
    #include <cstdlib>
    #include <format>
    #include <map>
    #include <ranges>
    #include <string>
    #include <vector>

    #include "OutputCheck.hpp"

namespace endo::test
{

namespace
{
    namespace fs = std::filesystem;

    /// @return The result of a test that fails.
    [[nodiscard]] TestResult failed(std::string message)
    {
        return { .outcome = TestOutcome::Fail, .failureMessage = std::move(message) };
    }

    /// @return The variables of the session: PATH of this process, a home of the test's own, and what the
    /// test states.
    [[nodiscard]] std::map<std::string, std::string, std::less<>> variablesOf(TestFile const& test,
                                                                              fs::path const& home)
    {
        auto variables = std::map<std::string, std::string, std::less<>> {};
        if (auto const* const path = std::getenv("PATH"))
            variables.emplace("PATH", path);
        variables.emplace("HOME", home.string());
        variables.emplace("ENDO_TEST_PRINTENV", ENDO_TEST_PRINTENV_PATH);
        for (auto const& [name, value]: test.mockEnv)
            variables.insert_or_assign(name, value);
        return variables;
    }

    /// Writes the auxiliary files of a test into a directory.
    /// @return What cannot be written, if anything.
    [[nodiscard]] std::expected<void, std::string> writeAuxiliaryFiles(TestFile const& test,
                                                                       fs::path const& directory)
    {
        auto& files = core::platform::NativeFileSystem::instance();
        for (auto const& [name, content]: test.auxiliaryFiles)
        {
            auto const path = directory / name;
            auto const written = files.createDirectories(path.parent_path()).and_then([&] {
                return files.writeFile(path, content);
            });
            if (!written)
                return std::unexpected { std::format("cannot write '{}': {}", name, written.error()) };
        }
        return {};
    }

    /// @return What is wrong with what a session showed and ended with; nothing if all is as expected.
    [[nodiscard]] std::optional<std::string> mismatchOf(TestFile const& test,
                                                        std::string const& output,
                                                        int exitCode)
    {
        if (!test.expectedErrors.empty())
        {
            for (auto const& part: test.expectedErrors)
                if (!output.contains(part))
                    return std::format(
                        "Expected the error \"{}\", got \"{}\"", part, escapeForDisplay(output));
            return std::nullopt;
        }
        if (exitCode != test.expectedExitCode)
            return std::format("Exit code mismatch: expected {}, got {}\n        Output: \"{}\"",
                               test.expectedExitCode,
                               exitCode,
                               escapeForDisplay(output));
        return outputMismatch(test, output);
    }

    [[nodiscard]] TestResult runTest(TestFile const& test)
    {
        auto const folder = core::testing::ScopedTempDir { "endo_test_prompt" };
        auto const work = folder / "work";
        auto const home = folder / "home";
        auto error = std::error_code {};
        fs::create_directories(work, error);
        fs::create_directories(home, error);
        if (auto const written = writeAuxiliaryFiles(test, work); !written)
            return failed(written.error());

        // Programs, redirects and commands take relative paths from the directory of the process.
        auto const current = core::testing::ScopedWorkingDirectory { work };
        auto const directory = core::platform::nativeWorkingDirectory();
        auto variables = core::platform::testing::TestProcessEnvironment { variablesOf(test, home) };
        auto terminal = TestPTY {};

        auto const interrupts = engine::InterruptCatcher { engine::IgnoredInterrupt::StaysIgnored };
        auto const hangUps = engine::HangUpCatcher {};
        auto session = interactive::PromptSession::create({
            .tty = terminal,
            .variables = variables,
            .workingDirectory = *directory,
            .places = { .initFile = std::nullopt, .completerFolders = {}, .home = std::nullopt },
            .trustFolder = folder / "trusted-configs",
            .moduleFolders = { work },
        });
        if (!session)
            return failed("No session: " + session.error());

        auto const lines =
            test.isSessionTest ? test.sessionPrompts : std::vector<std::string> { test.source };
        auto exitCode = (*session)->start().value_or(0);
        for (auto const& line: lines)
        {
            // A line comes without its last line break.
            auto const result = (*session)->run(std::string { rtrimNewlines(line) });
            exitCode = result.shellExit.value_or(result.outcome.status);
            if (result.shellExit)
                break;
        }
        (*session)->end(interactive::TerminalState::Present);

        // The terminal ends each line with `\r\n`.
        auto output = terminal.output();
        std::erase(output, '\r');
        auto mismatch = mismatchOf(test, output, exitCode);
        return { .outcome = mismatch ? TestOutcome::Fail : TestOutcome::Pass,
                 .failureMessage = std::move(mismatch).value_or(""),
                 .actualOutput = output,
                 .actualExitCode = exitCode };
    }
} // namespace

TestResult runAtPrompt(TestFile const& testFile)
{
    auto const start = std::chrono::steady_clock::now();
    auto result = runTest(testFile);
    result.testFile = &testFile;
    result.duration =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start);
    return result;
}

} // namespace endo::test

#else

namespace endo::test
{

TestResult runAtPrompt(TestFile const& testFile)
{
    // Which builds can run it differs, as which systems do: it is in no list of skipped tests.
    return { .testFile = &testFile,
             .outcome = TestOutcome::Skip,
             .skipReasons = { "this build of endo has no prompt on Isoline" },
             .isForOtherSystem = true };
}

} // namespace endo::test

#endif
