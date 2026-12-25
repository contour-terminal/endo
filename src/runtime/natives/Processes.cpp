// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <bit>
#include <chrono>
#include <format>
#include <ranges>
#include <utility>

#include <commands/CommandError.hpp>
#include <commands/DetachedStreams.hpp>
#include <platform/ProcessEnding.hpp>
#include <platform/WasmProgram.hpp>
#include <runtime/natives/Processes.hpp>
#include <runtime/natives/SystemText.hpp>

namespace endo::runtime::natives
{

namespace
{
    constexpr auto NotStarted = int64_t { 126 };
    constexpr auto NotFound = int64_t { 127 };

    /// Added to the number of a signal that ended a program.
    constexpr auto SignalBase = int64_t { 128 };

    /// These two have the same numbers on every system.
    constexpr auto InterruptSignal = 2;
    constexpr auto TerminateSignal = 15;

    /// What Windows ends a program with that does not handle Ctrl-C (STATUS_CONTROL_C_EXIT).
    constexpr auto WindowsInterrupted = std::bit_cast<int>(0xC000'013AU);

    /// How often and how long to wait for a press of Ctrl-C that has ended a program already.
    constexpr auto LatePressPauses = 5;
    constexpr auto LatePressPause = std::chrono::milliseconds { 1 };

    /// How long to wait until a program that nobody watches is looked at again.
    constexpr auto WaitPause = std::chrono::milliseconds { 1 };

    /// Whether Ctrl-C ended the program, and not the program itself.
    bool wasInterrupted(platform::WaitResult const& result)
    {
        if (result.signaled)
            return result.signal == InterruptSignal;
        return result.exitCode == SignalBase + InterruptSignal || result.exitCode == WindowsInterrupted;
    }

    /// The result of a program that did not run. It is spelled out, since both an optional and an expected
    /// can be made of an error.
    std::expected<void, CommandError> failure(CommandError error)
    {
        return std::unexpected(std::move(error));
    }

    /// What the exit of a program means.
    std::expected<void, CommandError> outcomeOf(
        std::string_view program,
        std::expected<platform::WaitResult, core::platform::PlatformError> const& ended)
    {
        if (!ended)
            return failure({ .code = 1, .message = std::format("it is unknown how '{}' ended", program) });
        auto const& result = *ended;
        if (result.signaled)
            return std::unexpected(
                CommandError { .code = SignalBase + result.signal,
                               .message = std::format("signal {} ended '{}'", result.signal, program) });
        if (result.exitCode != 0)
        {
            auto const code = commands::toErrorCode(result.exitCode);
            return std::unexpected(
                CommandError { .code = code, .message = std::format("'{}' ended with {}", program, code) });
        }
        return {};
    }

    /// The error of a program that did not run.
    std::unexpected<CommandError> didNotRun(int64_t code, std::string_view program, std::string_view reason)
    {
        return std::unexpected(
            CommandError { .code = code, .message = std::format("cannot run '{}': {}", program, reason) });
    }
} // namespace

std::expected<platform::SpawnConfig, CommandError> Processes::configOf(
    std::string_view program, std::span<std::string const> arguments) const
{
    auto const& environment = _dependencies.environment;
    auto const file = environment.findProgram(program);
    if (!file)
    {
        auto const path = toSystemPath(program);
        if (environment.isPath(program) && path && _dependencies.files.exists(*path))
            return didNotRun(NotStarted, program, "it is not a program");
        return didNotRun(NotFound, program, "there is no such program");
    }
    if (std::ranges::any_of(arguments, [](std::string const& text) { return text.contains('\0'); }))
        return didNotRun(NotStarted, program, "an argument contains the code point 0");
    auto config = platform::SpawnConfig {};
    config.program = *file;
    config.arguments.assign(arguments.begin(), arguments.end());
    config.stdinFd = _dependencies.streams.input;
    config.stdoutFd = _dependencies.streams.output;
    config.stderrFd = _dependencies.streams.errors;
    return platform::withWasmRunner(std::move(config), _dependencies.files, _dependencies.endoProgram);
}

std::expected<core::platform::ProcessId, CommandError> Processes::start(std::string_view program,
                                                                        platform::SpawnConfig const& config)
{
    auto const process = _dependencies.manager.spawn(config);
    if (!process)
    {
        auto const error = process.error();
        // Only Windows has such arguments; one with the code point 0 was refused above.
        if (error == core::platform::PlatformError::InvalidArgument)
            return didNotRun(
                NotStarted, program, "an argument for a batch file must not contain a line break");
        auto const code = error == core::platform::PlatformError::ProgramNotFound ? NotFound : NotStarted;
        return didNotRun(code, program, core::platform::toString(error));
    }
    return *process;
}

std::optional<std::expected<void, CommandError>> Processes::exec(std::string_view program,
                                                                 std::span<std::string const> arguments,
                                                                 StopQuestion const& stop)
{
    auto const config = configOf(program, arguments);
    if (!config)
        return failure(config.error());
    // A press from before the start is meant for the script, not for the program.
    if (stop())
        return std::nullopt;
    auto const process = start(program, *config);
    if (!process)
        return failure(process.error());

    // The terminal sends Ctrl-C to the program as well. What it does about that decides whether this stops.
    auto const ending = _dependencies.manager.wait(*process);
    // Asked in any case, since a press that the program has dealt with must not stop what comes next.
    auto wasPressed = stop();
    if (ending && wasInterrupted(*ending))
        for ([[maybe_unused]] auto const pause: std::views::iota(0, LatePressPauses))
        {
            if (wasPressed)
                break;
            _dependencies.pauser.pause(LatePressPause);
            wasPressed = stop();
        }
    if (wasPressed && (!ending || wasInterrupted(*ending)))
        return std::nullopt;
    return outcomeOf(program, ending);
}

std::optional<std::expected<void, CommandError>> Processes::execDetached(
    std::string_view program,
    std::span<std::string const> arguments,
    StopQuestion const& stop,
    std::string& errors)
{
    auto config = configOf(program, arguments);
    if (!config)
        return failure(config.error());
    if (stop())
        return std::nullopt;
    auto& manager = _dependencies.manager;
    auto const streams = commands::DetachedStreams::open(manager);
    if (!streams)
        return failure(didNotRun(NotStarted, program, streams.error()).error());
    auto const handles = (*streams)->handles();
    config->stdinFd = handles.input;
    config->stdoutFd = handles.output;
    config->stderrFd = handles.errors;
    config->processGroup = 0;
    auto const process = start(program, *config);
    if (!process)
        return failure(process.error());

    auto ending = platform::ProcessEnding { manager, *process, platform::SignalReach::Group };
    auto isStopped = false;
    auto result = ending.look();
    while (result && result->running)
    {
        isStopped = isStopped || stop();
        if (isStopped)
            ending.proceed();
        _dependencies.pauser.pause(WaitPause);
        result = ending.look();
    }
    errors = (*streams)->finish();
    if (isStopped)
        return std::nullopt;
    return outcomeOf(program, result);
}

std::optional<std::vector<ProcessInfo>> Processes::list(StopQuestion const& stop) const
{
    auto entries = _dependencies.provider.listUnlessStopped(stop);
    if (!entries)
        return std::nullopt;
    auto result = std::vector<ProcessInfo> {};
    for (auto& entry: *entries)
        result.push_back(ProcessInfo {
            .pid = entry.pid,
            .ppid = entry.ppid,
            .user = toValidUtf8(std::move(entry.user)),
            .cpu = entry.cpuPercent,
            .mem = entry.memKb * 1024,
            .command = toValidUtf8(std::move(entry.command)),
        });
    auto const own = _dependencies.control.ownProcess();
    if (!std::ranges::contains(result, own, &ProcessInfo::pid))
        result.push_back(ProcessInfo { .pid = own, .user = {}, .command = {} });
    std::ranges::sort(result, {}, &ProcessInfo::pid);
    return result;
}

std::expected<void, std::string> Processes::kill(int64_t process)
{
    return signal(TerminateSignal, process);
}

std::expected<void, std::string> Processes::signal(int64_t signal, int64_t process)
{
    // To the system, 0 and less are groups of processes.
    auto sent = std::expected<void, std::string> { std::unexpected("there is no such process") };
    if (process >= 1)
        sent = _dependencies.control.send(process, signal);
    return sent.transform_error([&](std::string const& reason) {
        return toValidUtf8(std::format("cannot send signal {} to process {}: {}", signal, process, reason));
    });
}

} // namespace endo::runtime::natives
