// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file TestServices.hpp
/// @brief Runs commands in tests.

#include <core/platform/Clock.hpp>
#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>
#include <core/platform/testing/TestWorkingDirectory.hpp>
#include <core/tui/ClipboardWriter.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <commands/Table.hpp>
#include <platform/Pipe.hpp>
#include <platform/Streams.hpp>
#include <platform/SystemInformation.hpp>
#include <platform/testing/MockProcessManager.hpp>
#include <platform/testing/MockProcessProvider.hpp>

#if !defined(_WIN32)
    #include <csignal>
#endif

namespace endo::commands::testing
{

using Arguments = std::vector<std::string>;

/// @return A new pipe.
inline std::unique_ptr<platform::Pipe> newPipe()
{
    auto pipe = platform::createPipe();
    REQUIRE(pipe.has_value());
    return std::move(*pipe);
}

/// Reads what is in a pipe, or waits up to ten seconds for something to arrive.
inline std::string readSome(platform::Pipe const& pipe)
{
    if (platform::waitForInput(pipe.reader(), std::chrono::seconds { 60 }) != platform::InputState::Ready)
        return "(nothing arrived)";
    auto buffer = std::array<char, 4096> {};
    auto const count = core::platform::platformRead(pipe.reader(), buffer.data(), buffer.size());
    return { buffer.data(), static_cast<std::size_t>(std::max<std::intptr_t>(count, 0)) };
}

/// Reads a pipe to its end.
inline std::string readAll(platform::Pipe const& pipe)
{
    auto result = std::string {};
    while (true)
    {
        auto const next = readSome(pipe);
        if (next.empty())
            return result;
        result += next;
    }
}

/// A system that always answers the same. Its time zone is an hour ahead of UTC.
class FixedSystem final: public platform::SystemInformation
{
  public:
    /// 2026-04-15 at 23:30:00 in UTC.
    static constexpr std::time_t Now = 1776295800;

    [[nodiscard]] std::optional<platform::SystemNames> names() const override
    {
        return platform::SystemNames {
            .system = "System", .node = "node", .release = "1.2", .machine = "machine"
        };
    }

    [[nodiscard]] std::optional<std::string> userName() const override { return "user"; }

    [[nodiscard]] std::optional<std::string> homeDirectory(
        std::string_view user, core::Environment const& environment) const override
    {
        if (user.empty())
            return environment.get("HOME");
        return user == "user" ? std::optional<std::string> { "/home/user" } : std::nullopt;
    }

    [[nodiscard]] std::optional<std::string> hostName() const override { return "node"; }

    [[nodiscard]] core::platform::ProcessId ownProcess() const override { return 7; }

    [[nodiscard]] unsigned processorCount() const override { return 4; }

    [[nodiscard]] std::filesystem::path temporaryDirectory(
        core::Environment const& environment) const override
    {
        return environment.get("TMPDIR").value_or("/tmp-of-system");
    }

    [[nodiscard]] std::chrono::system_clock::time_point now() const override
    {
        return std::chrono::system_clock::from_time_t(Now);
    }

    [[nodiscard]] std::tm localTime(std::time_t time) const override
    {
        return platform::nativeSystemInformation().utcTime(time + 3600);
    }

    [[nodiscard]] std::tm utcTime(std::time_t time) const override
    {
        return platform::nativeSystemInformation().utcTime(time);
    }
};

/// Everything commands share. Two commands may use it at the same time.
class Services
{
  public:
    Services()
    {
#if !defined(_WIN32)
        // As a process that runs pipelines has to: writing to a closed pipe is an error then, not the end.
        std::signal(SIGPIPE, SIG_IGN);
#endif
    }

    /// Runs a command.
    /// @return Its exit code, and what its last write ended with.
    std::pair<int, platform::WriteResult> run(Arguments const& arguments,
                                              core::platform::NativeHandle input,
                                              core::platform::NativeHandle output,
                                              core::platform::NativeHandle errors)
    {
        return runWords(endo::commands::writtenWords(arguments), input, output, errors);
    }

    /// The same with words that say where they come from.
    std::pair<int, platform::WriteResult> runWords(std::span<CommandWord const> arguments,
                                                   core::platform::NativeHandle input,
                                                   core::platform::NativeHandle output,
                                                   core::platform::NativeHandle errors)
    {
        auto const* const command = findCommand(arguments.front().text);
        if (command == nullptr)
            return { -1, platform::WriteResult::Failed };
        auto context = Context { .files = *fileSystem,
                                 .workingDirectory = workingDirectory,
                                 .environment = environment,
                                 .variables = variables,
                                 .processes = processes,
                                 .endoProgram = endoProgram,
                                 .processList = processList,
                                 .system = system,
                                 .highlighters = _highlighters,
                                 .clipboard = _clipboard,
                                 .input = input,
                                 .output = output,
                                 .errors = errors,
                                 .terminal = { .inputIsTerminal = inputIsTerminal },
                                 .stop = stop,
                                 .shell = shell,
                                 .variablesToChange = variablesToChange,
                                 .explainMissingFolder = &explainMissingFolder };
        auto const exitCode = runCommand(*command, context, arguments);
        return { exitCode, context.written };
    }

    core::platform::testing::InMemoryFileSystem files;
    core::platform::FileSystem* fileSystem = &files; ///< What commands get.
    core::platform::testing::TestWorkingDirectory workingDirectory;
    core::platform::testing::TestProcessEnvironment environment { { { "TMPDIR", "/tmp-of-user" } } };
    core::platform::ProcessEnvironment* variablesToChange = &environment; ///< What `cd` changes.
    platform::EnvironmentOverlay variables;
    platform::testing::MockProcessManager processes;
    std::filesystem::path endoProgram = "/bin/endo";
    platform::testing::MockProcessProvider processList;
    FixedSystem system;
    std::function<bool()> stop = [] {
        return false;
    };
    bool inputIsTerminal = false;
    ShellHooks const* shell = nullptr;
    std::function<std::string(std::string_view folder)> explainMissingFolder;

  private:
    core::tui::SyntaxHighlighterRegistry _highlighters;
    core::tui::ClipboardWriter _clipboard { [] -> core::tui::TerminalChannelResult {
                                               return std::unexpected(
                                                   core::tui::TerminalChannelError::NoTerminal);
                                           },
                                            core::platform::defaultSteadyClock() };
};

/// What a command that got all of its input at once did.
struct Outcome
{
    int exitCode = 0;
    std::string output;
    std::string errors;

    bool operator==(Outcome const&) const = default;
};

/// Runs a command that gets all of its input at once.
inline Outcome runWith(Services& services, Arguments const& arguments, std::string_view inputText = {})
{
    auto const input = newPipe();
    auto const output = newPipe();
    auto const errors = newPipe();
    REQUIRE(platform::writeAll(input->writer(), inputText) == platform::WriteResult::Complete);
    input->closeWriter();
    auto const exitCode = services.run(arguments, input->reader(), output->writer(), errors->writer()).first;
    output->closeWriter();
    errors->closeWriter();
    return { .exitCode = exitCode, .output = readAll(*output), .errors = readAll(*errors) };
}

/// The same with words that say where they come from.
inline Outcome runWords(Services& services,
                        std::span<CommandWord const> arguments,
                        std::string_view inputText = {})
{
    auto const input = newPipe();
    auto const output = newPipe();
    auto const errors = newPipe();
    REQUIRE(platform::writeAll(input->writer(), inputText) == platform::WriteResult::Complete);
    input->closeWriter();
    auto const exitCode =
        services.runWords(arguments, input->reader(), output->writer(), errors->writer()).first;
    output->closeWriter();
    errors->closeWriter();
    return { .exitCode = exitCode, .output = readAll(*output), .errors = readAll(*errors) };
}

/// @return The process manager of this system.
inline platform::ProcessManager& nativeProcesses()
{
#if defined(_WIN32)
    return platform::WindowsProcessManager::instance();
#else
    return platform::PosixProcessManager::instance();
#endif
}

} // namespace endo::commands::testing
