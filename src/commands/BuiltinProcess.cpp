// SPDX-License-Identifier: Apache-2.0
#include <core/platform/Clock.hpp>
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/WorkingDirectory.hpp>
#include <core/tui/ClipboardWriter.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>
#include <core/tui/TerminalChannel.hpp>

#include <atomic>
#include <csignal>
#include <exception>
#include <format>
#include <functional>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <commands/BuiltinProcess.hpp>
#include <commands/Context.hpp>
#include <commands/Endings.hpp>
#include <commands/NativeTerminal.hpp>
#include <commands/Table.hpp>
#include <platform/Process.hpp>
#include <platform/ProcessProvider.hpp>
#include <platform/Streams.hpp>
#include <platform/SystemInformation.hpp>

namespace endo::commands
{

namespace
{
    constexpr auto NotFound = 127;

    platform::ProcessManager& nativeProcessManager()
    {
#if defined(_WIN32)
        return platform::WindowsProcessManager::instance();
#else
        return platform::PosixProcessManager::instance();
#endif
    }

    /// Writes an error for which there is no command yet.
    void complain(std::string_view message)
    {
        std::ignore = platform::writeAll(
            core::platform::standardError(), std::format("endo: {}\n", message), [] { return false; });
    }

    /// How often Ctrl-C was pressed, for a command that goes on nevertheless.
    std::atomic<int> interrupts = 0;

    /// Runs a command with everything the system has.
    int runNatively(CommandDescription const& command, std::span<CommandWord const> arguments)
    {
        auto const workingDirectory = core::platform::nativeWorkingDirectory();
        auto const environment = core::platform::nativeProcessEnvironment();
        auto const processList = platform::createNativeProcessProvider();
        auto const highlighters = core::tui::SyntaxHighlighterRegistry {};
        auto clipboard = core::tui::ClipboardWriter { &core::tui::openControllingTerminal,
                                                      core::platform::defaultSteadyClock() };
        // Ctrl-C ends the process. Only `timeout` has to go on: its program gets the key as well and may
        // handle it, and would then run without a limit and in no job.
        if (command.spawnsChild)
            std::signal(InterruptSignal, [](int) { ++interrupts; });
        auto hasProgramBeenInterrupted = false;
        auto const hooks = ShellHooks { .jobGroup = [](int) { return std::nullopt; },
                                        .childEnded =
                                            [&](platform::WaitResult const& result, int) {
                                                hasProgramBeenInterrupted =
                                                    result.signaled && result.signal == InterruptSignal;
                                            } };
        auto const stop = std::function<bool()> { [seen = 0]() mutable {
            auto const now = interrupts.load();
            return std::exchange(seen, now) != now;
        } };
        // It has inherited the variables of `& { A = "1" }` already.
        auto const variables = platform::EnvironmentOverlay {};
        auto context = Context { .files = core::platform::NativeFileSystem::instance(),
                                 .workingDirectory = *workingDirectory,
                                 .environment = *environment,
                                 .variables = variables,
                                 .processes = nativeProcessManager(),
                                 .processList = *processList,
                                 .system = platform::nativeSystemInformation(),
                                 .highlighters = highlighters,
                                 .clipboard = clipboard,
                                 .input = core::platform::standardInput(),
                                 .output = core::platform::standardOutput(),
                                 .errors = core::platform::standardError(),
                                 .terminal = nativeTerminalProperties(core::platform::standardInput(),
                                                                      core::platform::standardOutput()),
                                 .stop = stop,
                                 .shell = &hooks,
                                 .childGroup = ChildGroup::Shared };
        auto const exitCode = runCommand(command, context, arguments);
        if (hasProgramBeenInterrupted && interrupts != 0)
        {
            // Ends the same way, since that is how endo learns of the key.
            std::signal(InterruptSignal, SIG_DFL);
            std::raise(InterruptSignal);
        }
        if (context.written != platform::WriteResult::Failed)
            return exitCode;
        complain(std::format("'{}' could not write its output", command.name));
        return exitCode != 0 ? exitCode : 1;
    }
} // namespace

std::optional<int> runBuiltinProcess(std::span<char const* const> arguments)
{
    if (arguments.empty() || arguments.front() != BuiltinOption)
        return std::nullopt;
    // The commands expect their name first.
    auto const texts = std::vector<std::string> { arguments.begin() + 1, arguments.end() };
    auto const* const command = texts.empty() ? nullptr : findCommand(texts.front());
    if (command == nullptr || command->run == nullptr)
    {
        complain(texts.empty() ? std::string { "--builtin needs the name of a command" }
                               : std::format("there is no built-in command '{}'", texts.front()));
        return NotFound;
    }
    if (command->changesProcess)
    {
        complain(std::format("'{}' has no effect in a process of its own", command->name));
        return static_cast<int>(NotStarted);
    }
    try
    {
        return runNatively(*command, writtenWords(texts));
    }
    catch (std::exception const& error)
    {
        complain(std::format("'{}' failed: {}", command->name, error.what()));
        return 1;
    }
}

} // namespace endo::commands
