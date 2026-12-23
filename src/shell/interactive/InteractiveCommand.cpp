// SPDX-License-Identifier: Apache-2.0
#include <shell/ShellIntegration.hpp>
#include <shell/TTY.hpp>
#include <shell/engine/ProcessHost.hpp>
#include <shell/interactive/InteractiveCommand.hpp>
#include <shell/interactive/InteractiveShell.hpp>
#include <shell/interactive/PromptSession.hpp>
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
#include <functional>
#include <print>
#include <random>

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

    auto const& files = core::platform::NativeFileSystem::instance();
    auto const variables = core::platform::nativeProcessEnvironment();
    auto const directory = core::platform::nativeWorkingDirectory();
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

    // In this order: Ctrl-C before the other signals; the terminal, which init.endo can set up, before the
    // session.
    auto const catcher = engine::InterruptCatcher { engine::IgnoredInterrupt::IsCaught };
    auto input = TerminalInputLine { { .integration = integration,
                                       .environment = *variables,
                                       .workingDirectory = *directory,
                                       .files = files } };
    auto const session =
        PromptSession::create({ .tty = tty, .variables = *variables, .workingDirectory = *directory });
    if (!session)
    {
        std::println(stderr, "endo: {}", session.error());
        return EXIT_FAILURE;
    }
    return InteractiveShell {
        { .input = input,
          .session = **session,
          .integration = integration,
          .tty = tty,
          .clock = core::defaultSteadyClock() }
    }.run();
}

} // namespace endo::interactive
