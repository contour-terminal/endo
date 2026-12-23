// SPDX-License-Identifier: Apache-2.0
#include <shell/ShellIntegration.hpp>
#include <shell/TTY.hpp>
#include <shell/engine/ProcessHost.hpp>
#include <shell/interactive/InteractiveCommand.hpp>
#include <shell/interactive/InteractiveShell.hpp>
#include <shell/interactive/PromptSession.hpp>
#include <shell/interactive/ShellVariables.hpp>
#include <shell/interactive/TerminalInputLine.hpp>

#include <core/Clock.hpp>
#include <core/platform/MachineId.hpp>
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/SystemInfo.hpp>
#include <core/platform/UserPaths.hpp>
#include <core/platform/WorkingDirectory.hpp>

#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <functional>
#include <print>
#include <random>
#include <vector>

#include <commands/SystemText.hpp>
#include <platform/SystemInformation.hpp>

namespace endo::interactive
{

namespace
{
    /// @return Gives a new number with each call, for the ids of ShellIntegration.
    std::function<std::uint64_t()> randomNumbers()
    {
        auto device = std::random_device {};
        auto seed = std::seed_seq { device(), device(), device(), device() };
        return [engine = std::mt19937_64 { seed }]() mutable {
            return engine();
        };
    }
} // namespace

namespace
{
    /// Runs the shell. All that it has opened is closed at the end.
    /// @param tty A terminal.
    /// @return The exit code of the shell.
    int runOn(TTY& tty)
    {
        auto const& files = core::platform::NativeFileSystem::instance();
        auto const variables = core::platform::nativeProcessEnvironment();
        auto const directory = core::platform::nativeWorkingDirectory();
        // Somebody can have deleted it.
        setShellVariables(*variables,
                          commands::currentDirectory(*directory).value_or(std::filesystem::path {}));
        auto integration =
            ShellIntegration { tty,
                               *variables,
                               ShellIntegration::Identity {
                                   .user = core::platform::userName(*variables).value_or(""),
                                   .hostName = core::platform::cachedHostName(),
                                   .machineId = core::platform::readMachineId(files),
                                   .pid = static_cast<int>(platform::nativeSystemInformation().ownProcess()),
                               },
                               randomNumbers() };
        integration.setInteractive(true);

        // Ctrl-C before the other signals, which the input line takes. The session before the input line,
        // which asks it about the language of the lines.
        auto const interrupts = engine::InterruptCatcher { engine::IgnoredInterrupt::IsCaught };
        auto const hangUps = engine::HangUpCatcher {};
        auto const config = core::platform::configHome(*variables);
        auto const session = PromptSession::create({
            .tty = tty,
            .variables = *variables,
            .workingDirectory = *directory,
            .integration = integration,
            .places = { .initFile = config.transform(
                            [](auto const& folder) { return folder / "endo" / "init.endo"; }),
                        .completerFolders = {},
                        .home = core::platform::homeDirectory(*variables) },
            // Looked up once, so that no config can change it.
            .trustFolder = config.value_or(std::filesystem::path {}) / "endo" / "trusted-configs",
            .moduleFolders =
                config ? std::vector { *config / "endo" / "modules" } : std::vector<std::filesystem::path> {},
        });
        if (!session)
        {
            std::println(stderr, "endo: {}", session.error());
            return EXIT_FAILURE;
        }
        auto input = TerminalInputLine { { .language = (*session)->language(),
                                           .history = (*session)->history(),
                                           .integration = integration,
                                           .environment = *variables,
                                           .workingDirectory = *directory,
                                           .files = files } };
        if (!input.isReady())
        {
            std::println(stderr, "endo: this terminal cannot show a prompt");
            return EXIT_FAILURE;
        }
        // Before init.endo runs, which can ask for colors.
        (*session)->setColorScheme(input.colorScheme());
        return InteractiveShell {
            { .input = input,
              .session = **session,
              .integration = integration,
              .tty = tty,
              .clock = core::defaultSteadyClock() }
        }.run();
    }
} // namespace

int runInteractive()
{
#if defined(_WIN32)
    auto& tty = WindowsTTY::instance();
#else
    auto& tty = RealTTY::instance();
#endif
    if (!tty.isTerminal())
    {
        std::println(stderr, "endo: interactive mode requires a terminal.");
        return EXIT_FAILURE;
    }
    auto exitCode = EXIT_FAILURE;
    try
    {
        exitCode = runOn(tty);
    }
    catch (std::exception const& error)
    {
        // The terminal is in its normal mode again: all that was in runOn() is gone.
        std::println(stderr, "endo: the shell has to end: {}", error.what());
    }
    if (engine::hasHungUp())
        engine::endByHangUp();
    return exitCode;
}

} // namespace endo::interactive
