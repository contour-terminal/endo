// SPDX-License-Identifier: Apache-2.0
#include <shell/agent/AgentContext.hpp>
#include <shell/agent/AgentRunCommand.hpp>
#include <shell/agent/CommandNames.hpp>
#include <shell/agent/HeadlessAgent.hpp>
#include <shell/agent/LineRunner.hpp>
#include <shell/agent/Models.hpp>
#include <shell/engine/ProcessHost.hpp>

#include <core/Environment.hpp>
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/WorkingDirectory.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <print>
#include <string>
#include <string_view>

#include <agent/AgentConfig.hpp>
#include <agent/RunCommand.hpp>
#include <commands/SystemText.hpp>
#include <platform/InstallPaths.hpp>
#include <platform/Process.hpp>

namespace endo::agentmode
{

namespace
{
    /// The exit code of a command that Ctrl-C has ended.
    constexpr auto Interrupted = 130;

    platform::ProcessManager& nativeProcesses()
    {
#if defined(_WIN32)
        return platform::WindowsProcessManager::instance();
#else
        return platform::PosixProcessManager::instance();
#endif
    }
} // namespace

int runAgentRunCommand(std::span<char const* const> args)
{
    auto const fail = [](std::string_view message) {
        std::println(stderr, "endo agent run: {}", message);
        return EXIT_FAILURE;
    };

    auto const options = agent::parseAgentRunArgs(args);
    if (!options)
        return fail(options.error());
    auto const endo = platform::executablePath();
    if (!endo)
        return fail("the program of endo itself was not found, so no command could run");
    auto const directory = core::platform::nativeWorkingDirectory();
    auto const folder = commands::currentDirectory(*directory);
    if (!folder)
        return fail("the working directory does not exist");

    auto const config = agent::loadAgentConfig();
    auto const models = ConfiguredModels::create(
        config, { .provider = options->provider.value_or(""), .model = options->model.value_or("") });
    if (!models)
        return fail(models.error());

    // While a line runs, Ctrl-C ends that with all its programs, and then the run. At any other time it ends
    // this process as usual.
    auto host = engine::ProcessHost { { .input = core::platform::standardInput(),
                                        .output = core::platform::standardOutput(),
                                        .errors = core::platform::standardError() } };
    auto isInterrupted = false;
    auto const isCancelled = [&] {
        isInterrupted = isInterrupted || host.takeInterrupt() == runtime::CtrlC::Pressed;
        return isInterrupted;
    };
    auto const runner = LineRunner { nativeProcesses(), *endo, isCancelled };
    auto const environment = core::LiveEnvironment {};
    auto const session = newSession();
    auto const names = CommandNames { { .session = session,
                                        .environment = environment,
                                        .files = core::platform::NativeFileSystem::instance(),
                                        .folder = *folder,
                                        .startPath = environment.get("PATH") } };
    auto const result =
        runHeadlessAgent(*options,
                         { .provider = (*models)->model(),
                           .httpClient = (*models)->httpClient(),
                           .config = config,
                           .context = buildAgentContext(*folder, core::LiveEnvironment {}),
                           .runLine =
                               [&](std::string const& line, std::chrono::milliseconds timeout) {
                                   auto const catcher =
                                       engine::InterruptCatcher { engine::IgnoredInterrupt::StaysIgnored };
                                   return runner.run(line, timeout);
                               },
                           .meaningOf = std::bind_front(&CommandNames::meaningOf, &names),
                           .isCancelled = [&] { return isInterrupted; },
                           .out = std::cout,
                           .err = std::cerr });
    if (isInterrupted)
        return Interrupted;
    return result.success ? EXIT_SUCCESS : EXIT_FAILURE;
}

} // namespace endo::agentmode
