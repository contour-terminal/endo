// SPDX-License-Identifier: Apache-2.0
#include <shell/agent/LineRunner.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>

#include <commands/SystemText.hpp>
#include <platform/Pipe.hpp>
#include <platform/PosixCompat.hpp>
#include <platform/ProcessEnding.hpp>
#include <platform/Streams.hpp>

namespace endo::agentmode
{

namespace
{
    /// How long a wait for output takes at most until the end of the shell and the time are looked at.
    constexpr auto LookInterval = std::chrono::milliseconds { 20 };

    /// How much output is kept. The tools show the model far less.
    constexpr auto OutputLimit = std::size_t { 1024 } * 1024;

    /// The exit code of a line that did not run.
    constexpr auto NotRun = 126;

    agent::ShellExecResult notRun(std::string_view reason)
    {
        return { .output = std::format("endo: the line did not run: {}\n", reason),
                 .exitCode = NotRun,
                 .timedOut = false };
    }

    /// What a look into a pipe has found.
    enum class Found : std::uint8_t
    {
        Nothing, ///< Nothing has come yet.
        Output,  ///< There can be more.
        End,     ///< Nobody can write any more.
    };

    /// Takes what a pipe has at the moment.
    /// @param reader Its end to read from.
    /// @param wait How long to wait for something.
    /// @param output Gets it, up to the limit.
    /// @return What there was.
    Found collect(core::platform::NativeHandle reader, std::chrono::milliseconds wait, std::string& output)
    {
        switch (platform::waitForInput(reader, wait))
        {
            case platform::InputState::Waiting: return Found::Nothing;
            case platform::InputState::Failed: return Found::End;
            case platform::InputState::Ready: break;
        }
        auto buffer = std::array<char, 4096> {};
        auto const count = platform::readAvailable(reader, buffer);
        output += std::string_view { buffer.data(), count }.substr(0, OutputLimit - output.size());
        return count != 0 ? Found::Output : Found::End;
    }
} // namespace

LineRunner::LineRunner(platform::ProcessManager& processes,
                       std::filesystem::path endo,
                       std::function<bool()> isCancelled):
    _processes { &processes }, _endo { std::move(endo) }, _isCancelled { std::move(isCancelled) }
{
}

agent::ShellExecResult LineRunner::run(std::string const& line, std::chrono::milliseconds timeout) const
{
    // Without a text, `endo -c` would start a shell that reads its standard input. And a text ends at its
    // first null character, so another line would run than the one that the user has seen.
    if (line.find_first_not_of(" \t\r\n") == std::string::npos)
        return notRun("it is empty");
    if (line.contains('\0'))
        return notRun("it contains a null character");

    auto const pipe = platform::createPipe();
    if (!pipe)
        return notRun(core::platform::toString(pipe.error()));
    auto const nullDevice = _processes->openFile("/dev/null", O_RDONLY);
    if (!nullDevice)
        return notRun(core::platform::toString(nullDevice.error()));

    auto config = platform::SpawnConfig {};
    config.program = _endo;
    config.arguments = { "-c", line };
    config.stdinFd = *nullDevice;
    config.stdoutFd = (*pipe)->writer();
    config.stderrFd = (*pipe)->writer();
    // git would ask for a password on the terminal, past the agent.
    config.environmentOverlay = { { "GIT_TERMINAL_PROMPT", "0" } };
    config.markBackgroundGroup();
    auto const process = _processes->spawn(config);
    _processes->closeHandle(*nullDevice);
    (*pipe)->closeWriter();
    if (!process)
        return notRun(core::platform::toString(process.error()));

    auto result = agent::ShellExecResult {};
    auto ending = platform::ProcessEnding { *_processes, *process, platform::SignalReach::Group };
    auto const deadline = std::chrono::steady_clock::now() + timeout;
    auto isEnding = false;
    auto isCancelled = false;
    while (true)
    {
        // Looked at first: what the shell wrote before its end is then in the pipe already.
        auto const end = ending.look();
        if (!end)
            return notRun(core::platform::toString(end.error()));
        if (!end->running)
        {
            result.exitCode = end->signaled ? 128 + end->signal : end->exitCode;
            break;
        }
        // The pipe can end before the shell does.
        if (collect((*pipe)->reader(), LookInterval, result.output) == Found::End)
            std::this_thread::sleep_for(LookInterval);
        if (!isEnding)
        {
            isCancelled = _isCancelled && _isCancelled();
            result.timedOut = !isCancelled && std::chrono::steady_clock::now() >= deadline;
            isEnding = isCancelled || result.timedOut;
        }
        if (isEnding)
            ending.proceed();
    }
    // A job that the line left behind can still have the pipe, so its end may never come.
    while (result.output.size() < OutputLimit
           && collect((*pipe)->reader(), {}, result.output) == Found::Output)
    {
    }
    result.output = commands::toValidUtf8(std::move(result.output));
    if (isCancelled)
        result.output += "\nendo: cancelled by the user\n";
    return result;
}

} // namespace endo::agentmode
