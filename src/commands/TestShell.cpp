// SPDX-License-Identifier: Apache-2.0

/// @file TestShell.cpp
/// @brief A small shell for the tests of jobs. With `--builtin` it runs a command, as endo does.
///
/// It writes `$ ` when it reads the next line, `::` once it has read it, and what became of it after `=> `.
/// A line is one of:
///
/// - `jobs`, `news`, `fg [N]`, `bg [N]`, `wait [N]`: see Jobs.
/// - `continue N`: sends SIGCONT to the job as another program would, and waits until endo has noticed.
/// - `hangup`: see Jobs::hangUp().
/// - `signal`: see Jobs::takeSignaledEnd().
/// - `echo?`: whether the terminal echoes keys.
/// - A pipeline of built-in commands and `P`, the program of the tests (also as an argument), with ` | `
/// between them and ` &` at the
///   end. In front of it can stand `capture`, `script` (without jobs), `input TEXT` and `loop` (up to five
///   times, until it is stopped).
///
/// The variable `ENDO_TEST_GAP` makes a moment last until Ctrl-C is pressed, and `gap` is written then:
///
/// - `job`: the process of a job has the terminal, but still handles signals as this shell does.
/// - `timeout`: `timeout` goes on after Ctrl-C already, but its program does not exist yet.
///
/// With `late-shell`, nothing is written: this shell pauses right after it has started a process.

#include <core/Environment.hpp>
#include <core/platform/Clock.hpp>
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/WorkingDirectory.hpp>
#include <core/tui/ClipboardWriter.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <ctime>
#include <expected>
#include <filesystem>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <commands/BuiltinProcess.hpp>
#include <commands/Jobs.hpp>
#include <commands/NativeTerminal.hpp>
#include <commands/PipeSupport.hpp>
#include <commands/Pipeline.hpp>
#include <commands/Table.hpp>
#include <platform/PosixCompat.hpp>
#include <platform/Process.hpp>
#include <platform/ProcessProvider.hpp>
#include <platform/SystemInformation.hpp>

#if !defined(_WIN32)
    #include <sys/ioctl.h>

    #include <pthread.h>
    #include <termios.h>
    #include <unistd.h>
#endif

using namespace endo::commands;

namespace
{

/// How often Ctrl-C was pressed.
std::atomic<int> presses = 0;

Interrupt takeInterrupt()
{
    return presses.exchange(0) != 0 ? Interrupt::Noted : Interrupt::None;
}

/// Makes the standard input the terminal of this process, as a terminal emulator does for a shell.
void ownTerminal()
{
    std::signal(SIGINT, [](int) { ++presses; });
#if !defined(_WIN32)
    if (isatty(STDIN_FILENO) == 0)
        return;
    setsid();
    ioctl(STDIN_FILENO, TIOCSCTTY, 0);
    std::signal(SIGTSTP, SIG_IGN);
#endif
}

#if !defined(_WIN32)

/// Says that a process is between two moments, and stays there until Ctrl-C was pressed, at most ten seconds.
void waitForKeyInGap()
{
    constexpr auto Message = std::string_view { "gap\n" };
    std::ignore = write(STDOUT_FILENO, Message.data(), Message.size());
    for ([[maybe_unused]] auto const each: std::views::iota(0, 1000))
    {
        auto pending = sigset_t {};
        auto const pause = timespec { .tv_sec = 0, .tv_nsec = 10'000'000 };
        // Either the key waits for this process, or its handler has just run.
        if ((sigpending(&pending) == 0 && sigismember(&pending, SIGINT) == 1)
            || nanosleep(&pause, nullptr) != 0)
            return;
    }
}

/// Makes the moments last in which a key can fall between two processes, see `ENDO_TEST_GAP` above.
void stretchGap(std::string_view firstArgument)
{
    auto const isBuiltin = firstArgument == BuiltinOption;
    auto const gap = core::LiveEnvironment {}.get("ENDO_TEST_GAP").value_or("");
    if (gap == "job" && !isBuiltin)
        pthread_atfork(nullptr, nullptr, [] {
            // At most ten seconds as well: all signals are held back here, so nothing but SIGKILL would end
            // this.
            for ([[maybe_unused]] auto const each: std::views::iota(0, 10'000))
            {
                if (tcgetpgrp(STDIN_FILENO) == getpid())
                {
                    waitForKeyInGap();
                    return;
                }
                usleep(1000);
            }
        });
    if (gap == "late-shell" && !isBuiltin)
        pthread_atfork(nullptr, [] { usleep(500'000); }, nullptr);
    if (gap == "timeout" && isBuiltin)
        pthread_atfork(&waitForKeyInGap, nullptr, nullptr);
}

#endif

bool echoesKeys()
{
#if defined(_WIN32)
    return false;
#else
    auto settings = termios {};
    return tcgetattr(STDIN_FILENO, &settings) == 0 && (settings.c_lflag & tcflag_t { ECHO }) != 0;
#endif
}

endo::platform::ProcessManager& nativeProcesses()
{
#if defined(_WIN32)
    return endo::platform::WindowsProcessManager::instance();
#else
    return endo::platform::PosixProcessManager::instance();
#endif
}

std::string describe(PipelineResult const& result)
{
    return std::visit(
        [](auto const& value) -> std::string {
            using Value = std::remove_cvref_t<decltype(value)>;
            if constexpr (std::is_same_v<Value, std::string>)
                return "ok: " + value;
            else if constexpr (std::is_same_v<Value, CommandError>)
                return std::format("{}: {}", value.code, value.message);
            else if constexpr (std::is_same_v<Value, Stopped>)
                return "interrupted";
            else
                return "other";
        },
        result);
}

std::string describe(std::vector<JobInfo> const& jobs)
{
    auto text = std::string {};
    for (auto const& job: jobs)
    {
        // In the order of JobState and JobMark.
        constexpr auto States = std::array { "running", "stopped", "ended" };
        constexpr auto Marks = std::array { "", "+", "-" };
        text += std::format("[{}]{} {} {}{}; ",
                            job.number,
                            Marks.at(std::to_underlying(job.mark)),
                            States.at(std::to_underlying(job.state)),
                            job.text,
                            job.error ? std::format(" ({})", job.error->code) : "");
    }
    return text.empty() ? "none" : text;
}

/// A session with its jobs.
class Shell
{
  public:
    /// @param program This program.
    explicit Shell(std::filesystem::path program): _program { std::move(program) } {}

    /// Runs a line.
    /// @return What became of it.
    std::string run(std::string const& line)
    {
        auto input = std::istringstream { line };
        auto words = std::vector<std::string> {};
        for (auto word = std::string {}; input >> word;)
            words.push_back(word);
        if (words.empty())
            return "nothing";
        auto const number =
            words.size() > 1 ? std::optional { static_cast<int>(std::strtol(words[1].c_str(), nullptr, 10)) }
                             : std::nullopt;
        auto const& action = words.front();
        if (action == "jobs")
            return describe(_jobs.list());
        if (action == "news")
            return describe(_jobs.takeNews());
        if (action == "hangup")
        {
            _jobs.hangUp();
            return "ok";
        }
        if (action == "signal")
        {
            auto const end = _jobs.takeSignaledEnd();
            return end ? std::format("{} by {}{}", end->code, end->signal, end->isStopped ? ", stopped" : "")
                       : "none";
        }
        if (action == "echo?")
            return echoesKeys() ? "echo" : "no echo";
        if (action == "fg")
            return describe(_jobs.continueInForeground(number, _interrupts));
        if (action == "wait")
            return describe(number ? _jobs.wait(*number, _interrupts) : _jobs.waitForAll(_interrupts));
        if (action == "bg")
        {
            auto const job = _jobs.continueInBackground(number);
            return job ? describe(std::vector { *job }) : describe(PipelineResult { job.error() });
        }
        if (action == "continue")
        {
            auto const group = _jobs.groupOf(number.value_or(1));
            if (!group || !nativeProcesses().sendSignal(-*group, SIGCONT))
                return "not sent";
            while (_jobs.list().front().state == JobState::Stopped)
                std::this_thread::sleep_for(std::chrono::milliseconds { 10 });
            return describe(_jobs.list());
        }
        return runPipeline(line, words);
    }

  private:
    std::string runPipeline(std::string const& line, std::span<std::string const> words)
    {
        auto pipeline = Pipeline { .text = line };
        auto* jobs = &_jobs;
        auto isLoop = false;
        while (true)
        {
            auto const& option = words.front();
            if (option == "capture")
            {
                pipeline.mode = OutputMode::Capture;
            }
            else if (option == "prompt")
            {
                // What follows is a command of PromptCommands.hpp and not one of run().
            }
            else if (option == "script")
            {
                jobs = nullptr;
            }
            else if (option == "loop")
            {
                isLoop = true;
            }
            else if (option == "input")
            {
                words = words.subspan(1);
                pipeline.input = words.front() + "\n";
            }
            else
            {
                break;
            }
            words = words.subspan(1);
        }
        if (words.back() == "&")
        {
            pipeline.placement = Placement::Background;
            words = words.first(words.size() - 1);
        }
        auto isName = true;
        for (auto const& word: words)
        {
            if (word == "|")
                isName = true;
            else if (std::exchange(isName, false))
                pipeline.stages.push_back(
                    word == "P" ? Stage { .kind = StageKind::Program, .name = ENDO_TEST_PROGRAM }
                                : Stage { .kind = StageKind::Builtin, .name = word });
            else
                pipeline.stages.back().arguments.push_back(
                    { .text = word == "P" ? ENDO_TEST_PROGRAM : word });
        }

        auto services = Services {
            .files = core::platform::NativeFileSystem::instance(),
            .workingDirectory = *_workingDirectory,
            .environment = *_environment,
            .processes = nativeProcesses(),
            .processList = *_processList,
            .system = endo::platform::nativeSystemInformation(),
            .highlighters = _highlighters,
            .makeClipboard =
                [] {
                    return core::tui::ClipboardWriter { [] -> core::tui::TerminalChannelResult {
                                                           return std::unexpected(
                                                               core::tui::TerminalChannelError::NoTerminal);
                                                       },
                                                        core::platform::defaultSteadyClock() };
                },
            .endoProgram = _program,
            .standard = { .input = core::platform::standardInput(),
                          .output = core::platform::standardOutput(),
                          .errors = core::platform::standardError() },
            .takeInterrupt = _interrupts.take,
            .noteInterrupt = _interrupts.note,
            .jobs = jobs,
        };
        auto result = endo::commands::run(pipeline, services);
        if (!isLoop)
            return describe(result);
        constexpr auto Limit = 5;
        auto rounds = 1;
        while (rounds < Limit && !std::holds_alternative<Stopped>(result))
        {
            result = endo::commands::run(pipeline, services);
            ++rounds;
        }
        return std::format("{} in round {}", describe(result), rounds);
    }

    std::filesystem::path _program; ///< Runs built-in commands.
    std::unique_ptr<core::platform::WorkingDirectory> _workingDirectory =
        core::platform::nativeWorkingDirectory();
    std::unique_ptr<core::platform::ProcessEnvironment> _environment =
        core::platform::nativeProcessEnvironment();
    std::unique_ptr<endo::platform::ProcessProvider> _processList =
        endo::platform::createNativeProcessProvider();
    core::tui::SyntaxHighlighterRegistry _highlighters;
    std::unique_ptr<JobTerminal> _terminal = nativeJobTerminal({ .input = core::platform::standardInput(),
                                                                 .output = core::platform::standardOutput(),
                                                                 .errors = core::platform::standardError() });
    Jobs _jobs { nativeProcesses(), _terminal.get() };
    InterruptSource _interrupts { .take = &takeInterrupt, .note = [] { ++presses; } };
};

} // namespace

int main(int argc, char const* argv[])
{
    auto const arguments = std::span { argv, static_cast<std::size_t>(argc) };
#if !defined(_WIN32)
    stretchGap(arguments.size() > 1 ? arguments[1] : "");
#endif
    if (auto const exitCode = runBuiltinProcess(arguments.subspan(1)))
        return *exitCode;

    ownTerminal();
    ignoreClosedPipes();
    auto shell = Shell { arguments.front() };
    auto line = std::string {};
    while (std::cout << "$ " << std::flush && std::getline(std::cin, line))
    {
        std::cout << "::\n" << std::flush;
        auto const result = shell.run(line);
        std::cout << "=> " << result << '\n';
    }
    return 0;
}
