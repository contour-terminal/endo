// SPDX-License-Identifier: Apache-2.0
#include "IsolineRunner.hpp"

#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/Types.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>
#include <core/platform/testing/TestWorkingDirectory.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "OutputCheck.hpp"
#include <frontend/Diagnostic.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/syntax/Parser.hpp>
#include <platform/PosixCompat.hpp>
#include <platform/Process.hpp>
#include <platform/Streams.hpp>
#include <program/Library.hpp>
#include <program/Program.hpp>
#include <program/System.hpp>
#include <runtime/Host.hpp>
#include <runtime/Session.hpp>

namespace endo::test
{

namespace
{
    namespace fs = std::filesystem;

    /// A directive that this mode does not handle yet.
    struct MissingDirective
    {
        std::string_view name;           ///< Its name.
        bool (*isUsed)(TestFile const&); ///< Whether a test has it.
    };

    constexpr auto MissingDirectives = std::array {
        MissingDirective { .name = "aux-file",
                           .isUsed = [](TestFile const& t) { return !t.auxiliaryFiles.empty(); } },
        MissingDirective { .name = "expect-clipboard",
                           .isUsed =
                               [](TestFile const& t) {
                                   return !t.expectedClipboard.empty() || t.expectedClipboardType.has_value()
                                          || t.expectedClipboardTarget.has_value();
                               } },
        MissingDirective { .name = "expect-env",
                           .isUsed = [](TestFile const& t) { return !t.expectedEnv.empty(); } },
        MissingDirective { .name = "expect-expr",
                           .isUsed = [](TestFile const& t) { return !t.expectExprs.empty(); } },
        MissingDirective { .name = "mock-clipboard",
                           .isUsed = [](TestFile const& t) { return t.mockClipboard.has_value(); } },
        MissingDirective { .name = "mock-cwd",
                           .isUsed = [](TestFile const& t) { return t.mockCwd.has_value(); } },
        MissingDirective { .name = "mock-env",
                           .isUsed = [](TestFile const& t) { return !t.mockEnv.empty(); } },
        MissingDirective { .name = "mock-which",
                           .isUsed = [](TestFile const& t) { return !t.mockWhichPaths.empty(); } },
        MissingDirective { .name = "module-path",
                           .isUsed = [](TestFile const& t) { return !t.modulePaths.empty(); } },
        MissingDirective {
            .name = "session-separator",
            .isUsed = [](TestFile const& t) { return t.isSessionTest && t.sourceFiles.empty(); } },
        MissingDirective { .name = "source-file",
                           .isUsed = [](TestFile const& t) { return !t.sourceFiles.empty(); } },
        MissingDirective { .name = "unused-detection",
                           .isUsed = [](TestFile const& t) { return t.unusedValueDetection; } },
    };

    /// The message if a source is accepted that should not be.
    constexpr auto ErrorNotFound = std::string_view { "Expected an error, but the source has none" };

    /// A file that is a standard stream of a program.
    class StreamFile
    {
      public:
        /// @param path The file, which is created. Throws std::runtime_error if that fails.
        /// @param flags How to open it, as for ProcessManager::openFile().
        StreamFile(fs::path path, int flags): _path { std::move(path) }
        {
            auto const handle = program::nativeProcesses().openFile(_path, flags | O_CREAT);
            if (!handle)
                throw std::runtime_error { "cannot create a file for a stream of a test" };
            _handle = *handle;
        }

        ~StreamFile() { program::nativeProcesses().closeHandle(_handle); }

        StreamFile(StreamFile const&) = delete;
        StreamFile(StreamFile&&) = delete;
        StreamFile& operator=(StreamFile const&) = delete;
        StreamFile& operator=(StreamFile&&) = delete;

        [[nodiscard]] core::platform::NativeHandle handle() const noexcept { return _handle; }

        /// @return Everything that was written.
        [[nodiscard]] std::string content() const
        {
            return core::platform::NativeFileSystem::instance().readFile(_path).value_or("(cannot be read)");
        }

      private:
        fs::path _path;
        core::platform::NativeHandle _handle = core::platform::InvalidHandle;
    };

    /// Writes what programs print at once to where commands write, so everything stays in order.
    class FileHost final: public runtime::Host
    {
      public:
        FileHost(StreamFile const& output, StreamFile const& errors) noexcept:
            _output { &output }, _errors { &errors }
        {
        }

        [[nodiscard]] platform::WriteResult write(runtime::Stream stream,
                                                  std::string_view text) noexcept override
        {
            auto const& file = stream == runtime::Stream::Output ? *_output : *_errors;
            // If the disk is full, the comparison of the output fails.
            return platform::writeAll(file.handle(), text);
        }

        [[nodiscard]] platform::WriteResult flush() noexcept override
        {
            return platform::WriteResult::Complete;
        }

        [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override { return runtime::CtrlC::NotPressed; }

      private:
        StreamFile const* _output;
        StreamFile const* _errors;
    };

    /// @return The errors among some messages.
    [[nodiscard]] std::vector<frontend::Diagnostic> errorsIn(std::vector<frontend::Diagnostic> diagnostics)
    {
        std::erase_if(diagnostics, [](frontend::Diagnostic const& each) {
            return each.severity != frontend::Severity::Error;
        });
        return diagnostics;
    }

    [[nodiscard]] std::string linesOf(std::vector<frontend::Diagnostic> const& diagnostics)
    {
        auto text = std::string {};
        for (auto const& diagnostic: diagnostics)
            text += "\n        " + program::toLine(diagnostic);
        return text;
    }

    /// @return The result of a test that fails.
    [[nodiscard]] TestResult failed(std::string message)
    {
        return { .outcome = TestOutcome::Fail, .failureMessage = std::move(message) };
    }

    /// @return The result of a test that is skipped.
    [[nodiscard]] TestResult skipped(std::vector<std::string> reasons)
    {
        return { .outcome = TestOutcome::Skip, .skipReasons = std::move(reasons) };
    }

    [[nodiscard]] bool expectsErrors(TestFile const& test)
    {
        return !test.expectedErrors.empty() || !test.expectedParseErrors.empty();
    }

    /// Compares errors with what is expected of them: a part of the message or of the hint.
    /// @param kind What the errors are called in the messages.
    /// @return What is wrong; nothing if each part is in an error, and each error has one of the parts.
    [[nodiscard]] std::optional<std::string> errorMismatch(std::string_view kind,
                                                           std::vector<std::string> const& expected,
                                                           std::vector<frontend::Diagnostic> const& errors)
    {
        auto const has = [](frontend::Diagnostic const& error, std::string const& part) {
            return error.message.contains(part) || error.hint.contains(part);
        };
        for (auto const& part: expected)
            if (std::ranges::none_of(errors, [&](auto const& error) { return has(error, part); }))
                return std::format("Expected the {} \"{}\", got:{}", kind, part, linesOf(errors));
        for (auto const& error: errors)
            if (std::ranges::none_of(expected, [&](auto const& part) { return has(error, part); }))
                return std::format("Unexpected {}:{}", kind, linesOf({ error }));
        return std::nullopt;
    }

    /// @return The errors that the parser finds in a source.
    [[nodiscard]] std::vector<frontend::Diagnostic> parseErrorsIn(std::string source, std::string name)
    {
        auto diagnostics = frontend::Diagnostics { name };
        std::ignore = frontend::syntax::parse(std::move(source), std::move(name), diagnostics);
        return errorsIn(diagnostics.all() | std::ranges::to<std::vector>());
    }

    /// @param source The source.
    /// @return The result of a test whose source has no program.
    [[nodiscard]] TestResult resultOf(TestFile const& test, std::string source, program::Rejection rejection)
    {
        auto errors = errorsIn(std::move(rejection.diagnostics));
        switch (rejection.kind)
        {
            case program::RejectionKind::Defect: return failed("Not compiled:" + linesOf(errors));
            case program::RejectionKind::NotSupported:
                // The checks are over, so the error that is expected was not found.
                if (expectsErrors(test))
                    return failed(std::string { ErrorNotFound });
                return skipped(errors | std::views::transform(&frontend::Diagnostic::message)
                               | std::ranges::to<std::vector>());
            case program::RejectionKind::Mistake: break;
        }
        auto const parseErrors = parseErrorsIn(std::move(source), frontend::pathForMessage(test.path));
        std::erase_if(errors, [&](frontend::Diagnostic const& error) {
            return std::ranges::any_of(parseErrors, [&](frontend::Diagnostic const& other) {
                return error.file == other.file && error.range == other.range
                       && error.message == other.message;
            });
        });
        auto mismatch = errorMismatch("parse error", test.expectedParseErrors, parseErrors).or_else([&] {
            return errorMismatch("error", test.expectedErrors, errors);
        });
        return { .outcome = mismatch ? TestOutcome::Fail : TestOutcome::Pass,
                 .failureMessage = std::move(mismatch).value_or("") };
    }

    /// Compares what a program did with what is expected.
    /// @param errors What it wrote to standard error.
    /// @return What is wrong; nothing if all is right.
    [[nodiscard]] std::optional<std::string> mismatchOf(TestFile const& test,
                                                        std::string const& output,
                                                        int exitCode,
                                                        std::string const& errors)
    {
        auto const details = errors.empty()
                                 ? std::string {}
                                 : std::format("\n        Errors: \"{}\"", escapeForDisplay(errors));
        if (exitCode != test.expectedExitCode)
            return std::format("Exit code mismatch: expected {}, got {}\n        Output: \"{}\"{}",
                               test.expectedExitCode,
                               exitCode,
                               escapeForDisplay(output),
                               details);
        if (test.expectNonEmptyOutput && output.empty())
            return "Expected non-empty output, but output was empty" + details;
        auto const expectsNothing =
            test.expectedOutput.empty() && !test.expectNonEmptyOutput && test.expectedExitCode == 0;
        if (expectsNothing && !output.empty())
            return std::format(
                "The test expects nothing, but it prints \"{}\"{}", escapeForDisplay(output), details);
        return outputMismatch(test, output).transform([&](std::string const& text) {
            return text + details;
        });
    }

    /// @return Why the program was stopped, if it did not end by itself: then its exit code says nothing.
    [[nodiscard]] std::optional<std::string> stopOf(runtime::Ending const& ending)
    {
        if (auto const* const abandoned = std::get_if<runtime::Abandoned>(&ending))
            return "The program was stopped: " + abandoned->reason;
        if (std::holds_alternative<runtime::Cancelled>(ending))
            return "The program was cancelled";
        return std::nullopt;
    }

    /// Runs the program of a test.
    [[nodiscard]] TestResult runProgram(TestFile const& test, program::Program program)
    {
        auto const folder = core::testing::ScopedTempDir { "endo_test" };
        auto const work = folder / "work";
        fs::create_directory(work);
        auto const input = StreamFile { folder / "input", O_RDONLY };
        auto const output = StreamFile { folder / "output", O_WRONLY | O_APPEND };
        auto const errors = StreamFile { folder / "errors", O_WRONLY | O_APPEND };

        auto variables = std::map<std::string, std::string, std::less<>> {};
        for (auto const* const name: { "PATH", "HOME", "USERPROFILE", "SystemRoot" })
            if (auto const* const value = std::getenv(name))
                variables.emplace(name, value);
        auto environment = core::platform::testing::TestProcessEnvironment { std::move(variables) };
        auto directory = core::platform::testing::TestWorkingDirectory { frontend::pathForMessage(work) };

        auto system = program::System { {
            .variables = environment,
            .directory = directory,
            .terminal = {},
            .standard = { .input = input.handle(), .output = output.handle(), .errors = errors.handle() },
            .endoProgram = "endo",
        } };
        auto host = FileHost { output, errors };
        auto const ending = system.createSession(host).and_then(
            [&](runtime::Session session) { return program::run(session, std::move(program)); });
        if (!ending)
            return failed("Not run: " + ending.error());

        if (auto stopped = stopOf(*ending))
            return failed(*std::move(stopped));
        auto const [code, message] = program::exitOf(*ending, test.relativePath);
        auto printed = output.content();
        auto mismatch = mismatchOf(test, printed, code, errors.content() + message);
        return { .outcome = mismatch ? TestOutcome::Fail : TestOutcome::Pass,
                 .failureMessage = std::move(mismatch).value_or(""),
                 .actualOutput = std::move(printed),
                 .actualExitCode = code };
    }

    /// Checks, compiles and runs a test.
    [[nodiscard]] TestResult runTest(TestFile const& test)
    {
        if (expectsErrors(test) && (!test.expectedOutput.empty() || test.expectedExitCode != 0))
            return failed("expect-error and expect/expect-exit are mutually exclusive");

        auto missing = std::vector<std::string> {};
        for (auto const& [name, isUsed]: MissingDirectives)
            if (isUsed(test))
                missing.push_back(std::format("not supported yet: the directive '{}'", name));
        if (!missing.empty())
            return skipped(std::move(missing));

        auto const& files = core::platform::NativeFileSystem::instance();
        auto source = files.readFile(test.path);
        if (!source)
            return failed(source.error());
        auto modules = frontend::FileModuleSource { files, {} };
        auto program = program::compile(test.path, *source, modules, program::LibraryCompiler::instance());
        if (!program)
            return resultOf(test, *std::move(source), std::move(program).error());
        if (expectsErrors(test))
            return failed(std::string { ErrorNotFound });
        return runProgram(test, *std::move(program));
    }

} // namespace

TestResult runOnIsoline(TestFile const& testFile)
{
    auto const start = std::chrono::steady_clock::now();
    auto result = runTest(testFile);
    result.testFile = &testFile;
    result.duration =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start);
    return result;
}

} // namespace endo::test
