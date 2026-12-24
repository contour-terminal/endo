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
#include <core/platform/FileSystem.hpp>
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
#include <memory>
#include <optional>
#include <print>
#include <random>
#include <vector>

#include <commands/SystemText.hpp>
#include <platform/InstallPaths.hpp>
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

#if defined(_WIN32)
    using NativeTTY = WindowsTTY;
#else
    using NativeTTY = RealTTY;
#endif

    /// The environment of a shell, with the variables that each one sets.
    struct Surroundings
    {
        Surroundings()
        {
            // Somebody can have deleted the folder.
            setShellVariables(*variables,
                              commands::currentDirectory(*directory).value_or(std::filesystem::path {}));
        }

        core::platform::FileSystem const& files = core::platform::NativeFileSystem::instance();
        std::unique_ptr<core::platform::ProcessEnvironment> variables =
            core::platform::nativeProcessEnvironment();
        std::unique_ptr<core::platform::WorkingDirectory> directory =
            core::platform::nativeWorkingDirectory();
        ShellIntegration integration { NativeTTY::instance(),
                                       *variables,
                                       ShellIntegration::Identity {
                                           .user = core::platform::userName(*variables).value_or(""),
                                           .hostName = core::platform::cachedHostName(),
                                           .machineId = core::platform::readMachineId(files),
                                           .pid = static_cast<int>(
                                               platform::nativeSystemInformation().ownProcess()),
                                       },
                                       randomNumbers() };
    };

    /// @return The folders of the completers that Endo ships: what is installed, then in a debug build the
    /// source tree.
    std::vector<std::filesystem::path> shippedCompleterFolders()
    {
        auto folders = std::vector<std::filesystem::path> {};
        if (auto installed = platform::resolveDataDir("completers"); !installed.empty())
            folders.push_back(std::move(installed));
#if defined(ENDO_COMPLETERS_DIR)
        folders.emplace_back(ENDO_COMPLETERS_DIR);
#endif
        return folders;
    }

    /// Runs the shell. All that it has opened is closed at the end.
    /// @param tty A terminal.
    /// @param options What the user has chosen.
    /// @return How the shell has ended.
    ShellEnd runOn(TTY& tty, ShellOptions const& options)
    {
        auto around = Surroundings {};
        auto& [files, variables, directory, integration] = around;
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
            .places = { .initFile = options.profile == Profile::Used
                                        ? config.transform([](auto const& folder) {
                                              return folder / "endo" / "init.endo";
                                          })
                                        : std::nullopt,
                        .completerFolders = options.profile == Profile::Used && config
                                                ? std::vector { *config / "endo" / "completers" }
                                                : std::vector<std::filesystem::path> {},
                        .shippedCompleterFolders = shippedCompleterFolders(),
                        .home = core::platform::homeDirectory(*variables) },
            // Looked up once, so that no config can change it.
            .trustFolder = config.value_or(std::filesystem::path {}) / "endo" / "trusted-configs",
            .moduleFolders = options.moduleFolders,
        });
        if (!session)
        {
            std::println(stderr, "endo: {}", session.error());
            return { .exitCode = EXIT_FAILURE, .terminal = TerminalState::Present };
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
            return { .exitCode = EXIT_FAILURE, .terminal = TerminalState::Present };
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

int runInteractive(ShellOptions const& options)
{
    auto& tty = NativeTTY::instance();
    if (!tty.isTerminal())
    {
        std::println(stderr, "endo: interactive mode requires a terminal.");
        return EXIT_FAILURE;
    }
    auto end = ShellEnd { .exitCode = EXIT_FAILURE, .terminal = TerminalState::Present };
    try
    {
        end = runOn(tty, options);
    }
    catch (std::exception const& error)
    {
        // The terminal is in its normal mode again: all that was in runOn() is gone.
        std::println(stderr, "endo: the shell has to end: {}", error.what());
    }
    // The end of the terminal's input can arrive before the signal.
    if (end.terminal == TerminalState::Gone || engine::hasHungUp())
        engine::endByHangUp();
    return end.exitCode;
}

int runText(std::string const& text, std::vector<std::string> const& arguments, ShellOptions const& options)
{
    auto around = Surroundings {};
    auto const interrupts = engine::InterruptCatcher { engine::IgnoredInterrupt::StaysIgnored };
    auto const session = PromptSession::create({
        .tty = NativeTTY::instance(),
        .variables = *around.variables,
        .workingDirectory = *around.directory,
        .integration = around.integration,
        .use = PromptSession::Use::Text,
        .arguments = arguments,
        .places = {},
        .trustFolder = {},
        .moduleFolders = options.moduleFolders,
    });
    if (!session)
    {
        std::println(stderr, "endo: {}", session.error());
        return EXIT_FAILURE;
    }
    auto const result = (*session)->run(text);
    (*session)->end(TerminalState::Present);
    return result.shellExit.value_or(result.outcome.status);
}

} // namespace endo::interactive
