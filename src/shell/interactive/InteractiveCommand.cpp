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
#if defined(ENDO_ENABLE_AGENT) && ENDO_ENABLE_AGENT
    #include <shell/agent/Models.hpp>
    #include <shell/agent/PromptAgent.hpp>

    #include <agent/AgentConfig.hpp>
    #include <platform/Process.hpp>
#endif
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

#if defined(ENDO_ENABLE_AGENT) && ENDO_ENABLE_AGENT
    platform::ProcessManager& nativeProcesses()
    {
    #if defined(_WIN32)
        return platform::WindowsProcessManager::instance();
    #else
        return platform::PosixProcessManager::instance();
    #endif
    }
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

    /// @return The folders of the completers that Endo ships; none if it does not know where it is itself.
    std::vector<std::filesystem::path> shippedCompleterFolders()
    {
        auto folder = platform::resolveDataDir("completers");
        return folder.empty() ? std::vector<std::filesystem::path> {} : std::vector { std::move(folder) };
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
#if defined(ENDO_ENABLE_AGENT) && ENDO_ENABLE_AGENT
        // Before any config can change it.
        auto const startPath = variables->get("PATH");
#endif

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
            .memory = options.memory,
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
                                           .files = files,
#if defined(ENDO_ENABLE_AGENT) && ENDO_ENABLE_AGENT
                                           .agentKey = PromptComponent::AgentKey::StartsMode
#endif
        } };
        if (!input.isReady())
        {
            std::println(stderr, "endo: this terminal cannot show a prompt");
            return { .exitCode = EXIT_FAILURE, .terminal = TerminalState::Present };
        }
        // Before init.endo runs, which can ask for colors.
        (*session)->setColorScheme(input.colorScheme());
        AgentMode* agent = nullptr;
#if defined(ENDO_ENABLE_AGENT) && ENDO_ENABLE_AGENT
        auto promptAgent = agentmode::PromptAgent { {
            .terminal = input.terminal(),
            .runtime = input.runtime(),
            .workingDirectory = *directory,
            .environment = *variables,
            .files = files,
            .startPath = startPath,
            .processes = nativeProcesses(),
            .endo = platform::executablePath(),
            .loadConfig = [] { return agent::loadAgentConfig(); },
            .openModels =
                [](agent::AgentConfig const& settings) {
                    return agentmode::ConfiguredModels::create(settings, {});
                },
            .isTerminalGone = &engine::hasHungUp,
            .trace = options.agentTrace,
        } };
        agent = &promptAgent;
#endif
        return InteractiveShell {
            { .input = input,
              .session = **session,
              .integration = integration,
              .tty = tty,
              .clock = core::defaultSteadyClock(),
              .agent = agent }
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
        .memory = options.memory,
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
