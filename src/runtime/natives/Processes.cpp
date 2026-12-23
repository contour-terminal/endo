// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <chrono>
#include <format>
#include <tuple>
#include <utility>

#include <runtime/natives/Processes.hpp>
#include <runtime/natives/SystemText.hpp>

namespace endo::runtime::natives
{

namespace
{
    using std::chrono::milliseconds;

    constexpr auto NotStarted = int64_t { 126 };
    constexpr auto NotFound = int64_t { 127 };

    /// Added to the number of a signal that ended a program.
    constexpr auto SignalBase = int64_t { 128 };

    /// These two have the same numbers on every system.
    constexpr auto KillSignal = 9;
    constexpr auto TerminateSignal = 15;

    /// Between two looks at a running program: short at first, since most programs are quick.
    constexpr auto ShortestPause = milliseconds { 1 };
    constexpr auto LongestPause = milliseconds { 20 };

    /// How long a program may take to end after each of EndingSignals.
    constexpr auto Patience = milliseconds { 1'000 };

    /// What a program gets, one after the other, until it ends. 0 is no signal.
    constexpr auto EndingSignals = std::array { 0, TerminateSignal, KillSignal };

    /// What the exit of a program means.
    std::expected<void, CommandError> outcomeOf(std::string_view program, platform::WaitResult const& result)
    {
        if (result.signaled)
            return std::unexpected(
                CommandError { .code = SignalBase + result.signal,
                               .message = std::format("signal {} ended '{}'", result.signal, program) });
        if (result.exitCode != 0)
            return std::unexpected(
                CommandError { .code = result.exitCode,
                               .message = std::format("'{}' ended with {}", program, result.exitCode) });
        return {};
    }

    /// The error of a program that did not run.
    std::unexpected<CommandError> didNotRun(int64_t code, std::string_view program, std::string_view reason)
    {
        return std::unexpected(
            CommandError { .code = code, .message = std::format("cannot run '{}': {}", program, reason) });
    }
} // namespace

std::optional<std::expected<void, CommandError>> Processes::exec(std::string_view program,
                                                                 std::span<std::string const> arguments,
                                                                 StopQuestion const& stop)
{
    // The results are spelled out, since both an optional and an expected can be made of an error.
    using Result = std::expected<void, CommandError>;

    auto const& environment = _dependencies.environment;
    auto const file = environment.findProgram(program);
    if (!file)
    {
        auto const path = toSystemPath(program);
        if (environment.isPath(program) && path && _dependencies.files.exists(*path))
            return Result { didNotRun(NotStarted, program, "it is not a program") };
        return Result { didNotRun(NotFound, program, "there is no such program") };
    }
    if (std::ranges::any_of(arguments, [](std::string const& text) { return text.contains('\0'); }))
        return Result { didNotRun(NotStarted, program, "an argument contains the code point 0") };

    auto config = platform::SpawnConfig {};
    config.program = *file;
    config.arguments.assign(arguments.begin(), arguments.end());
    auto const process = _dependencies.manager.spawn(config);
    if (!process)
    {
        auto const error = process.error();
        auto const code = error == core::platform::PlatformError::ProgramNotFound ? NotFound : NotStarted;
        return Result { didNotRun(code, program, core::platform::toString(error)) };
    }

    auto pause = ShortestPause;
    while (true)
    {
        auto const ending = endingOf(*process);
        if (!ending)
            return Result { didNotRun(NotStarted, program, core::platform::toString(ending.error())) };
        if (*ending)
            return outcomeOf(program, **ending);
        if (stop())
        {
            end(*process);
            return std::nullopt;
        }
        _dependencies.pauser.pause(pause);
        pause = std::min(pause * 2, LongestPause);
    }
}

std::vector<ProcessInfo> Processes::list() const
{
    auto result = std::vector<ProcessInfo> {};
    for (auto& entry: _dependencies.provider.listProcesses())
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

Processes::Ending Processes::endingOf(core::platform::ProcessId process)
{
    return _dependencies.manager.wait(process, platform::WaitFlag::NoHang)
        .transform([](platform::WaitResult const& result) -> std::optional<platform::WaitResult> {
            // This is how the manager says that the process still runs.
            if (result.exitCode == -1 && !result.signaled)
                return std::nullopt;
            return result;
        });
}

void Processes::end(core::platform::ProcessId process)
{
    for (auto const signal: EndingSignals)
    {
        // If it cannot be sent, the process has just ended, which the next look finds out.
        if (signal != 0)
            std::ignore = _dependencies.manager.sendSignal(process, signal);
        auto waited = milliseconds { 0 };
        while (waited < Patience)
        {
            auto const ending = endingOf(process);
            if (!ending || *ending)
                return;
            _dependencies.pauser.pause(LongestPause);
            waited += LongestPause;
        }
    }
}

} // namespace endo::runtime::natives
