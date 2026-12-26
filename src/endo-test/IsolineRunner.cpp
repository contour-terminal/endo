// SPDX-License-Identifier: Apache-2.0
#include "IsolineRunner.hpp"

#include <core/Environment.hpp>
#include <core/platform/Clock.hpp>
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/Types.hpp>
#include <core/platform/WorkingDirectory.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>
#include <core/platform/testing/TestWorkingDirectory.hpp>
#include <core/testing/ScopedTempDir.hpp>
#include <core/testing/ScopedWorkingDirectory.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "MockClipboard.hpp"
#include "MockSystem.hpp"
#include "OutputCheck.hpp"
#include "TestProcesses.hpp"
#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/ShellProperties.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/StringEscape.hpp>
#include <frontend/syntax/TestCorpus.hpp>
#include <platform/PosixCompat.hpp>
#include <platform/Process.hpp>
#include <platform/ProgramSearch.hpp>
#include <platform/Streams.hpp>
#include <program/EmbeddedLibrary.hpp>
#include <program/Program.hpp>
#include <program/System.hpp>
#include <runtime/Host.hpp>
#include <runtime/Session.hpp>
#include <runtime/ShellProperties.hpp>
#include <verifier/InstalledSolver.hpp>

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
        // With `# source-file:`, the prompts are the parts of one program.
        MissingDirective {
            .name = "session-separator",
            .isUsed = [](TestFile const& t) { return t.isSessionTest && t.sourceFiles.empty(); } },
        MissingDirective { .name = "unused-detection",
                           .isUsed = [](TestFile const& t) { return t.unusedValueDetection; } },
    };

    /// The value of `# mock-system:` that MockSystem stands for.
    constexpr auto StructuredSystem = std::string_view { "structured" };

    /// The values of `# only-on:`, and which of them stands for this system.
    constexpr auto SystemNames = std::array<std::string_view, 2> { "posix", "windows" };
#if defined(_WIN32)
    constexpr auto ThisSystem = SystemNames[1];
#else
    constexpr auto ThisSystem = SystemNames[0];
#endif

    /// The value of `# module-path:` that stands for the folder of the library that comes with endo.
    constexpr auto StandardLibraryPath = std::string_view { "STDLIB" };

    /// That folder, for the strict language.
    constexpr auto StrictLibraryFolder = std::string_view { "data/stdlib" };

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

    /// Keeps the properties of the shell that a test sets. Nobody uses them but the test.
    class KeptProperties final: public runtime::ShellProperties
    {
      public:
        [[nodiscard]] runtime::PropertyChange set(std::string_view name,
                                                  runtime::PropertyValue const& value) noexcept override
        {
            if (frontend::findShellProperty(name) == nullptr)
                return runtime::PropertyChange::Refused;
            _values.insert_or_assign(std::string { name }, value);
            return runtime::PropertyChange::Made;
        }

        [[nodiscard]] std::optional<runtime::PropertyValue> get(std::string_view name) noexcept override
        {
            auto const found = _values.find(name);
            return found != _values.end() ? std::optional { found->second } : std::nullopt;
        }

      private:
        /// Of the values that the shell has at first, those that a test reads.
        std::map<std::string, runtime::PropertyValue, std::less<>> _values { { "Shell.integration", true } };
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

    /// @return The warnings among some messages.
    [[nodiscard]] std::vector<frontend::Diagnostic> warningsIn(
        std::vector<frontend::Diagnostic> const& diagnostics)
    {
        return diagnostics | std::views::filter([](frontend::Diagnostic const& each) {
                   return each.severity == frontend::Severity::Warning;
               })
               | std::ranges::to<std::vector>();
    }

    /// @return Whether a part is in the message or in the hint.
    [[nodiscard]] bool has(frontend::Diagnostic const& diagnostic, std::string_view part)
    {
        return diagnostic.message.contains(part) || diagnostic.hint.contains(part);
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
        for (auto const& part: expected)
            if (std::ranges::none_of(errors, [&](auto const& error) { return has(error, part); }))
                return std::format("Expected the {} \"{}\", got:{}", kind, part, linesOf(errors));
        for (auto const& error: errors)
            if (std::ranges::none_of(expected, [&](auto const& part) { return has(error, part); }))
                return std::format("Unexpected {}:{}", kind, linesOf({ error }));
        return std::nullopt;
    }

    /// @return What is wrong if a warning is expected that is not there.
    [[nodiscard]] std::optional<std::string> missingWarning(TestFile const& test,
                                                            std::vector<frontend::Diagnostic> const& warnings)
    {
        for (auto const& part: test.expectedWarnings)
            if (std::ranges::none_of(warnings, [&](auto const& warning) { return has(warning, part); }))
                return std::format("Expected the warning \"{}\", got:{}", part, linesOf(warnings));
        return std::nullopt;
    }

    /// @return The warnings that a test does not expect.
    [[nodiscard]] std::vector<std::string> otherWarnings(TestFile const& test,
                                                         std::vector<frontend::Diagnostic> const& warnings)
    {
        auto lines = std::vector<std::string> {};
        for (auto const& warning: warnings)
            if (std::ranges::none_of(test.expectedWarnings,
                                     [&](auto const& part) { return has(warning, part); }))
                lines.push_back(program::toLine(warning));
        return lines;
    }

    /// @return The errors that the parser finds in a source.
    [[nodiscard]] std::vector<frontend::Diagnostic> parseErrorsIn(std::string source, std::string name)
    {
        auto diagnostics = frontend::Diagnostics { name };
        std::ignore = frontend::syntax::parse(std::move(source), std::move(name), diagnostics);
        return errorsIn(diagnostics.all() | std::ranges::to<std::vector>());
    }

    /// The source of a test, and where it seems to be.
    struct Source
    {
        fs::path path; ///< Its imports are looked for from here.
        std::string text;
        std::vector<fs::path> searchPaths; ///< Where they are looked for then.
    };

    /// @return The result of a test whose source has no program.
    [[nodiscard]] TestResult resultOf(TestFile const& test, Source source, program::Rejection rejection)
    {
        auto const warnings = warningsIn(rejection.diagnostics);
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
            case program::RejectionKind::Mistake:
            case program::RejectionKind::NotProven: break;
        }
        auto const parseErrors = parseErrorsIn(std::move(source.text), frontend::pathForMessage(source.path));
        std::erase_if(errors, [&](frontend::Diagnostic const& error) {
            return std::ranges::any_of(parseErrors, [&](frontend::Diagnostic const& other) {
                return error.file == other.file && error.range == other.range
                       && error.message == other.message;
            });
        });
        auto mismatch = errorMismatch("parse error", test.expectedParseErrors, parseErrors)
                            .or_else([&] { return errorMismatch("error", test.expectedErrors, errors); })
                            .or_else([&] { return missingWarning(test, warnings); });
        return { .outcome = mismatch ? TestOutcome::Fail : TestOutcome::Pass,
                 .failureMessage = std::move(mismatch).value_or(""),
                 .notes = otherWarnings(test, warnings) };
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
        auto const expectsNothing = test.expectedOutput.empty() && !test.expectNonEmptyOutput
                                    && test.expectedExitCode == 0 && test.expectExprs.empty()
                                    && test.expectedEnv.empty();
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

    /// Where a test runs: a folder that is deleted afterwards.
    class Workspace
    {
      public:
        Workspace()
        {
            fs::create_directory(work);
            fs::create_directory(home);
        }

        core::testing::ScopedTempDir folder { "endo_test" };
        fs::path work = folder / "work"; ///< The working directory of the program, with the auxiliary files.
        fs::path home = folder / "home"; ///< The home directory.
    };

    /// What a program did.
    struct Execution
    {
        runtime::Ending ending;
        std::string output;
        std::string errors;
        std::optional<std::string> variableMismatch;  ///< See variableMismatch().
        std::optional<std::string> clipboardMismatch; ///< See checkClipboardExpectations().
    };

    /// The endo of this build, which runs scripts in the strict language, for tests with `# needs-endo`.
    /// Empty if this build has none, or if nothing can stand in for it in PATH, as on Windows.
#if defined(ENDO_TEST_ENDO_PATH) && !defined(_WIN32)
    constexpr auto TestedEndo = std::string_view { ENDO_TEST_ENDO_PATH };
#else
    constexpr auto TestedEndo = std::string_view {};
#endif

    /// The variables that name the home directory, on one system or another.
    constexpr auto HomeVariables = std::array<std::string_view, 2> { "HOME", "USERPROFILE" };

    /// @return The variables that the program of a test starts with: those of this process that programs
    /// need, and
    ///         those of the test. The home directory is an empty one of the test if it states no other, never
    ///         that of whoever runs the tests.
    [[nodiscard]] std::map<std::string, std::string, std::less<>> variablesOf(TestFile const& test,
                                                                              Workspace const& workspace)
    {
        auto variables = std::map<std::string, std::string, std::less<>> {};
        for (auto const* const name: { "PATH", "SystemRoot" })
            if (auto const* const value = std::getenv(name))
                variables.emplace(name, value);
        // The program that prints a variable as a program that a test starts gets it.
        variables.emplace("ENDO_TEST_PRINTENV", ENDO_TEST_PRINTENV_PATH);

        auto home =
            test.mockSystem ? std::string { MockSystem::Folder } : frontend::pathForMessage(workspace.home);
        for (auto const& [name, value]: test.mockEnv)
        {
            if (std::ranges::contains(std::span { HomeVariables }, name))
                home = value;
            variables.insert_or_assign(name, value);
        }
        for (auto const name: HomeVariables)
            variables.emplace(name, home); // Not if the test states it.
        return variables;
    }

    /// @return The names of the variables that also programs started by a test get.
    [[nodiscard]] std::set<std::string> variablesForPrograms(TestFile const& test)
    {
        auto names = std::set<std::string> { HomeVariables.begin(), HomeVariables.end() };
        names.insert_range(test.mockEnv | std::views::keys);
        return names;
    }

    /// @return What is wrong with the variables that a program has set; nothing if all are as expected.
    [[nodiscard]] std::optional<std::string> variableMismatch(TestFile const& test,
                                                              core::Environment const& variables)
    {
        for (auto const& [name, expected]: test.expectedEnv)
            if (auto const value = variables.get(name); value != expected)
                return std::format("The variable '{}' should be \"{}\", but is {}",
                                   name,
                                   expected,
                                   value ? std::format("\"{}\"", *value) : "not set");
        return std::nullopt;
    }

    /// Runs a program with what its test says of the system.
    /// @return What it did, or why it cannot be run.
    [[nodiscard]] std::expected<Execution, std::string> execute(TestFile const& test,
                                                                Workspace const& workspace,
                                                                program::Program program,
                                                                codegen::ValueMemory memory)
    {
        auto const input = StreamFile { workspace.folder / "input", O_RDONLY };
        auto const output = StreamFile { workspace.folder / "output", O_WRONLY | O_APPEND | O_TRUNC };
        auto const errors = StreamFile { workspace.folder / "errors", O_WRONLY | O_APPEND | O_TRUNC };

        auto variables = variablesOf(test, workspace);
        auto namesForPrograms = variablesForPrograms(test);
        if (test.needsEndo)
        {
            auto const folder = makeEndoFolder(workspace.folder.path());
            if (!folder)
                return std::unexpected { folder.error() };
            variables["PATH"] = std::format("{}:{}", frontend::pathForMessage(*folder), variables["PATH"]);
            namesForPrograms.emplace("PATH");
        }
        auto environment = core::platform::testing::TestProcessEnvironment { std::move(variables) };
        auto processes =
            TestProcesses { program::nativeProcesses(), environment, std::move(namesForPrograms) };
        // As in the shell, the working directory of the session is that of the process, from where programs,
        // redirects and commands take relative paths. The tests run one after the other. One that invents its
        // working directory still has a real one, so that none of its files can end up elsewhere.
        auto const current = core::testing::ScopedWorkingDirectory { workspace.work };
        auto const realDirectory = core::platform::nativeWorkingDirectory();
        auto inventedDirectory = core::platform::testing::TestWorkingDirectory { test.mockCwd.value_or(
            std::string { MockSystem::Folder }) };
        auto& directory = test.mockSystem || test.mockCwd ? inventedDirectory : *realDirectory;
        auto mockSystem = std::optional<MockSystem> {};
        if (test.mockSystem)
            mockSystem.emplace();
        auto surroundings = program::System::Surroundings {
            .variables = environment,
            .directory = directory,
            .terminal = {},
            .standard = { .input = input.handle(), .output = output.handle(), .errors = errors.handle() },
            .endoProgram = "endo",
            .processes = processes,
            .files = mockSystem ? mockSystem->files() : core::platform::NativeFileSystem::instance(),
        };
        if (mockSystem)
        {
            surroundings.entries = &mockSystem->entries();
            surroundings.processList = &mockSystem->processes();
            surroundings.control = &mockSystem->control();
            surroundings.conventions = {}; // Its paths are written the same way on every system.
        }
        auto const programs = test.mockWhichPaths | std::ranges::to<platform::ProgramTable>();
        if (!programs.empty())
            surroundings.conventions.knownPrograms = &programs;

        // `clip` talks to a scripted terminal, never to the one running the tests.
        auto const terminalName = test.mockClipboard.value_or(std::string { DefaultClipboardTerminal });
        auto clipboard = mockClipboardTerminal(terminalName);
        if (!clipboard)
            return std::unexpected { std::format("Unknown mock-clipboard terminal \"{}\"", terminalName) };
        auto clipboardClock = core::platform::ManualClock {};
        surroundings.makeClipboard = [&clipboard, &clipboardClock] {
            return core::tui::ClipboardWriter { clipboard->factory(clipboardClock), clipboardClock };
        };

        auto system = program::System { std::move(surroundings) };
        auto host = FileHost { output, errors };
        auto properties = KeptProperties {};
        return system.createSession(host, nullptr, &properties)
            .and_then([&](runtime::Session session) -> std::expected<runtime::Ending, std::string> {
                if (memory == codegen::ValueMemory::Counted)
                    if (auto const filled = session.fillFreedObjects(); !filled)
                        return std::unexpected { filled.error() };
                return program::run(session, std::move(program), [&system](runtime::Host& threadHost) {
                    return system.createThreadSession(threadHost);
                });
            })
            .transform([&](runtime::Ending ending) {
                return Execution { .ending = std::move(ending),
                                   .output = output.content(),
                                   .errors = errors.content(),
                                   .variableMismatch = variableMismatch(test, environment),
                                   .clipboardMismatch = checkClipboardExpectations(test, *clipboard) };
            });
    }

    /// Evaluates an `# expect-expr:`.
    /// @param expr The expression, in which `_` is what the test printed, without line breaks at the end.
    /// @return What is wrong; nothing if it is `true`.
    [[nodiscard]] std::optional<std::string> expressionMismatch(std::string_view expr,
                                                                std::string_view printed)
    {
        constexpr auto Name = std::string_view { "endoTestOutput" };
        auto modules = frontend::FileModuleSource { core::platform::NativeFileSystem::instance(), {} };
        auto program = program::compile("expect-expr.endo",
                                        std::format("uses console\nlet {} = \"{}\"\nprintln ({})\n",
                                                    Name,
                                                    frontend::syntax::escapedText(rtrimNewlines(printed)),
                                                    rewriteUnderscoreTokens(expr, Name)),
                                        modules,
                                        program::EmbeddedLibrary::instance());
        if (!program)
            return std::format("expect-expr `{}` has errors:{}", expr, linesOf(program.error().diagnostics));
        auto const execution =
            execute(TestFile {}, Workspace {}, *std::move(program), codegen::ValueMemory::Collected);
        if (!execution)
            return std::format("expect-expr `{}` cannot be run: {}", expr, execution.error());
        auto const value = rtrimNewlines(execution->output);
        if (value == "true")
            return std::nullopt;
        return std::format(
            "expect-expr `{}` is `{}` for the output \"{}\"", expr, value, escapeForDisplay(printed));
    }

    /// Runs the program of a test.
    [[nodiscard]] TestResult runProgram(TestFile const& test,
                                        Workspace const& workspace,
                                        program::Program program,
                                        codegen::ValueMemory memory)
    {
        auto const warnings = warningsIn(program.warnings);
        auto const execution = execute(test, workspace, std::move(program), memory);
        if (!execution)
            return failed("Not run: " + execution.error());
        if (auto stopped = stopOf(execution->ending))
            return failed(*std::move(stopped));

        auto const [code, message] = program::exitOf(execution->ending, test.relativePath);
        auto mismatch = mismatchOf(test, execution->output, code, execution->errors + message)
                            .or_else([&] { return execution->variableMismatch; })
                            .or_else([&] { return execution->clipboardMismatch; })
                            .or_else([&] { return missingWarning(test, warnings); });
        for (auto const& expr: test.expectExprs)
            if (!mismatch)
                mismatch = expressionMismatch(expr, execution->output);
        return { .outcome = mismatch ? TestOutcome::Fail : TestOutcome::Pass,
                 .failureMessage = std::move(mismatch).value_or(""),
                 .notes = otherWarnings(test, warnings),
                 .actualOutput = execution->output,
                 .actualExitCode = code };
    }

    /// Makes one program of several, as if each was typed behind the ones before it. A program has only one
    /// line `uses`, so the effects of all go to the top.
    [[nodiscard]] std::string joinSources(std::vector<std::string> const& sources)
    {
        constexpr auto Uses = std::string_view { "uses " };
        auto effects = std::string {};
        auto text = std::string {};
        for (auto const& source: sources)
            for (auto const part: source | std::views::split('\n'))
            {
                auto line = std::string_view { part };
                if (line.ends_with('\r')) // As on Windows.
                    line.remove_suffix(1);
                if (line.starts_with(Uses))
                    effects.append(effects.empty() ? "" : ", ").append(line.substr(Uses.size()));
                else
                    text += line;
                text += '\n';
            }
        return effects.empty() ? text : std::format("{}{}\n{}", Uses, effects, text);
    }

    /// Finds the source of a test, and writes its auxiliary files.
    /// @return The source, or what is wrong: a file that cannot be read or written, or a kind that does not
    /// exist.
    [[nodiscard]] std::expected<Source, std::string> prepareSource(TestFile const& test,
                                                                   Workspace const& workspace)
    {
        auto const& files = core::platform::NativeFileSystem::instance();
        for (auto const& [name, content]: test.auxiliaryFiles)
        {
            auto const path = workspace.work / name;
            auto const written = files.createDirectories(path.parent_path()).and_then([&] {
                return files.writeFile(path, content);
            });
            if (!written)
                return std::unexpected { std::format("cannot write '{}': {}", name, written.error()) };
        }
        auto source = Source { .path = test.path, .text = test.wholeSource, .searchPaths = {} };
        for (auto const& path: test.modulePaths)
            source.searchPaths.push_back(path == StandardLibraryPath
                                             ? fs::path { ENDO_SOURCE_DIR } / StrictLibraryFolder
                                             : fs::path { path });
        if (!test.sourceFiles.empty())
        {
            auto sources = std::vector<std::string> {};
            for (auto const& name: test.sourceFiles)
            {
                auto text = files.readFile(fs::path { ENDO_SOURCE_DIR } / name);
                if (!text)
                    return std::unexpected { std::format("cannot read '{}': {}", name, text.error()) };
                sources.push_back(*std::move(text));
            }
            sources.push_back(test.wholeSource);
            source.path = fs::path { ENDO_SOURCE_DIR } / test.sourceFiles.front();
            source.text = joinSources(sources);
        }
        if (!test.auxiliaryFiles.empty())
        {
            // An auxiliary file comes before one of the same name beside the source file.
            if (!test.sourceFiles.empty())
                source.searchPaths.insert(source.searchPaths.begin(), source.path.parent_path());
            source.path = workspace.work / source.path.filename();
        }
        if (test.sessionFile)
        {
            auto path = frontend::syntax::testing::sessionPath(*test.sessionFile, source.path);
            if (!path)
                return std::unexpected { std::format("there is no session-file '{}'", *test.sessionFile) };
            // The folder of a completer is another one, but the modules stay beside the test.
            source.searchPaths.insert(source.searchPaths.begin(), source.path.parent_path());
            source.path = *std::move(path);
        }
        return source;
    }

    /// Checks, compiles and runs a test.
    [[nodiscard]] program::LibraryModules& libraryFor(codegen::ValueMemory memory)
    {
        if (memory == codegen::ValueMemory::Counted)
            return program::EmbeddedLibrary::counted();
        return program::EmbeddedLibrary::instance();
    }

    [[nodiscard]] TestResult runTest(TestFile const& test,
                                     frontend::EffectChecks effects,
                                     codegen::ValueMemory memory)
    {
        if (expectsErrors(test) && (!test.expectedOutput.empty() || test.expectedExitCode != 0))
            return failed("expect-error and expect/expect-exit are mutually exclusive");
        if (test.mockSystem && *test.mockSystem != StructuredSystem)
            return failed(std::format("There is no mock-system '{}'", *test.mockSystem));

        if (test.onlyOn)
        {
            if (!std::ranges::contains(std::span { SystemNames }, *test.onlyOn))
                return failed(std::format("There is no system '{}' for only-on", *test.onlyOn));
            if (*test.onlyOn != ThisSystem)
                return { .outcome = TestOutcome::Skip,
                         .skipReasons = { std::format("only on {}", *test.onlyOn) },
                         .isForOtherSystem = true };
        }

        // Which builds can run it differs, as which systems do: it is in no list of skipped tests.
        if (test.needsEndo && !hasTestedEndo())
            return { .outcome = TestOutcome::Skip,
                     .skipReasons = { "this build cannot give a script its endo" },
                     .isForOtherSystem = true };

        auto missing = std::vector<std::string> {};
        for (auto const& [name, isUsed]: MissingDirectives)
            if (isUsed(test))
                missing.push_back(std::format("not supported yet: the directive '{}'", name));
        if (!missing.empty())
            return skipped(std::move(missing));

        auto const workspace = Workspace {};
        auto source = prepareSource(test, workspace);
        if (!source)
            return failed(source.error());
        auto modules =
            frontend::FileModuleSource { core::platform::NativeFileSystem::instance(), source->searchPaths };
        auto program = program::compile(source->path,
                                        source->text,
                                        modules,
                                        libraryFor(memory),
                                        effects,
                                        codegen::InterruptChecks::InLongRuns,
                                        { .choice = {}, .solver = verifier::openInstalledSolver });
        if (!program)
            return resultOf(test, *std::move(source), std::move(program).error());
        if (expectsErrors(test))
            return failed(std::string { ErrorNotFound });
        return runProgram(test, workspace, *std::move(program), memory);
    }

} // namespace

bool hasTestedEndo() noexcept
{
    return !TestedEndo.empty();
}

std::expected<fs::path, std::string> makeEndoFolder(fs::path const& parent)
{
    auto& files = core::platform::NativeFileSystem::instance();
    auto folder = parent / "bin";
    auto const script = folder / "endo";
    // Quoted for the shell: a `'` ends the quoted text, stands for itself, and starts the next.
    auto path = std::string {};
    for (auto const character: TestedEndo)
        path += character == '\'' ? std::string { "'\\''" } : std::string { character };
    return files.createDirectories(folder)
        .and_then([&] { return files.writeFile(script, std::format("#!/bin/sh\nexec '{}' \"$@\"\n", path)); })
        .and_then([&] { return files.setPermissions(script, fs::perms::owner_all); })
        .transform([&] { return std::move(folder); })
        .transform_error(
            [](std::string const& reason) { return "cannot make the endo of the test: " + reason; });
}

TestResult runOnIsoline(TestFile const& testFile, frontend::EffectChecks effects, codegen::ValueMemory memory)
{
    auto const start = std::chrono::steady_clock::now();
    auto result = runTest(testFile, effects, memory);
    result.testFile = &testFile;
    result.duration =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start);
    return result;
}

} // namespace endo::test
