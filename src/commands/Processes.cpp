// SPDX-License-Identifier: Apache-2.0
#include <core/platform/PlatformError.hpp>
#include <core/platform/Types.hpp>

#include <chrono>
#include <csignal>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <commands/Commands.hpp>
#include <commands/InlineArgParser.hpp>
#include <commands/KillCommand.hpp>
#include <commands/PgrepCommand.hpp>
#include <commands/PidofCommand.hpp>
#include <commands/PkillCommand.hpp>
#include <commands/ProcessMatch.hpp>
#include <commands/Reader.hpp>
#include <commands/Rendering.hpp>
#include <commands/TimeoutCommand.hpp>
#include <platform/EnvironmentBlock.hpp>
#include <platform/PosixCompat.hpp>
#include <platform/ProcessEnding.hpp>
#include <platform/ProgramSearch.hpp>
#include <platform/Signals.hpp>

namespace endo::commands
{

namespace
{
    using core::platform::PlatformError;
    using core::platform::ProcessId;

    constexpr auto KillHelp =
        std::string_view { "# kill\n"
                           "\n"
                           "Send signals to processes or jobs.\n"
                           "\n"
                           "## Usage\n"
                           "\n"
                           "`kill [-SIGNAL | -s SIGNAL] PID|%JOB ...`\n"
                           "`kill -l`\n"
                           "\n"
                           "## Options\n"
                           "\n"
                           "| Option | Description |\n"
                           "|---|---|\n"
                           "| `-SIGNAL` | Signal to send by name or number (default: `TERM`) |\n"
                           "| `-s SIGNAL` | Signal to send (POSIX style) |\n"
                           "| `-l` | List available signal names |\n"
                           "| `-h`, `--help` | Show this help message |\n"
                           "\n"
                           "## Signals\n"
                           "\n"
                           "`kill -l` lists the names and the numbers they have on this system.\n"
                           "\n"
                           "## Examples\n"
                           "\n"
                           "| Example | Description |\n"
                           "|---|---|\n"
                           "| `kill 1234` | Send `SIGTERM` to process 1234 |\n"
                           "| `kill -9 1234` | Send `SIGKILL` to process 1234 |\n"
                           "| `kill -TERM 1234` | Send `SIGTERM` by name |\n"
                           "| `kill %1` | Send `SIGTERM` to job 1 |\n"
                           "| `kill -s USR1 5678` | Send `SIGUSR1` (POSIX style) |\n"
                           "| `kill -l` | List all signal names |\n" };

    constexpr auto PgrepHelp =
        std::string_view { "# pgrep\n"
                           "\n"
                           "Print PIDs of processes matched by name or command-line pattern.\n"
                           "\n"
                           "## Usage\n"
                           "\n"
                           "`pgrep [OPTIONS] PATTERN`\n"
                           "\n"
                           "## Options\n"
                           "\n"
                           "| Option | Description |\n"
                           "|---|---|\n"
                           "| `-f` | Match PATTERN against the full command line |\n"
                           "| `-x` | Require an exact (anchored) match |\n"
                           "| `-i` | Case-insensitive pattern match |\n"
                           "| `-v` | Invert the match: select non-matching processes |\n"
                           "| `-c` | Print only the count of matched processes |\n"
                           "| `-l` | Print the process name along with the PID |\n"
                           "| `-n` | Match only the newest (highest PID) process |\n"
                           "| `-o` | Match only the oldest (lowest PID) process |\n"
                           "| `-u USER[,USER]` | Only match processes owned by listed users |\n"
                           "| `-d DELIM` | Delimiter between printed PIDs (default: newline) |\n"
                           "| `-h`, `--help` | Show this help message |\n"
                           "\n"
                           "## Notes\n"
                           "\n"
                           "- PATTERN is an ECMAScript regular expression.\n"
                           "- Unlike `pkill`, the shell's own process can appear in the results.\n"
                           "- Matching runs against the platform's most reliable command field "
                           "(argv[0] on Linux, the command string on Darwin/Windows); `-f` is "
                           "accepted for CLI compatibility but targets the same field.\n"
                           "- Exit status is 0 if at least one process matched, 1 otherwise.\n"
                           "\n"
                           "## Examples\n"
                           "\n"
                           "| Example | Description |\n"
                           "|---|---|\n"
                           "| `pgrep sleep` | Print PIDs of every process matching `sleep` |\n"
                           "| `pgrep -x sleep` | Only exact name matches |\n"
                           "| `pgrep -l ssh` | Print `pid name` for each match |\n"
                           "| `pgrep -c -u alice bash` | Count alice's bash processes |\n"
                           "| `pgrep -d , sleep` | Separate PIDs with a comma |\n" };

    constexpr auto PidofHelp = std::string_view {
        "# pidof\n"
        "\n"
        "Print PIDs of running processes matching program names.\n"
        "\n"
        "## Usage\n"
        "\n"
        "`pidof [OPTIONS] PROGRAM...`\n"
        "\n"
        "## Options\n"
        "\n"
        "| Option | Description |\n"
        "|---|---|\n"
        "| `-s` | Single shot: print at most one PID |\n"
        "| `-q` | Quiet: print nothing, only set the exit status |\n"
        "| `-S SEP`, `--separator SEP` | Separator between printed PIDs (default: space) |\n"
        "| `-d SEP` | Alias for `-S` (sysvinit compatibility) |\n"
        "| `-o PID[,PID]` | Omit the listed PIDs from the result (repeatable) |\n"
        "| `-h`, `--help` | Show this help message |\n"
        "\n"
        "## Notes\n"
        "\n"
        "- Program names are matched exactly against the platform's process "
        "name (argv[0] or its basename on Linux, the command name on "
        "Darwin/Windows).\n"
        "- On Windows, matching is case-insensitive and a trailing `.exe` is "
        "ignored.\n"
        "- PIDs are printed on one line, newest (highest PID) first.\n"
        "- The shell's own process is included when it matches; use `-o` to "
        "exclude specific PIDs.\n"
        "- Exit status is 0 if at least one PID was found, 1 otherwise.\n"
        "\n"
        "## Examples\n"
        "\n"
        "| Example | Description |\n"
        "|---|---|\n"
        "| `pidof sleep` | Print PIDs of every process named `sleep` |\n"
        "| `pidof -s sleep` | Print only the newest matching PID |\n"
        "| `pidof -q sleep` | No output; exit 0 only if a `sleep` process exists |\n"
        "| `pidof -d , sleep` | Separate PIDs with a comma |\n"
        "| `pidof -o 1234 sleep` | Exclude PID 1234 from the result |\n"
    };

    constexpr auto PkillHelp =
        std::string_view { "# pkill\n"
                           "\n"
                           "Send signals to processes matched by name or command-line pattern.\n"
                           "\n"
                           "## Usage\n"
                           "\n"
                           "`pkill [OPTIONS] [-SIGNAL] PATTERN`\n"
                           "\n"
                           "## Options\n"
                           "\n"
                           "| Option | Description |\n"
                           "|---|---|\n"
                           "| `-SIGNAL` | Signal to send by name or number (default: `TERM`) |\n"
                           "| `-s SIGNAL` | Signal to send (POSIX style) |\n"
                           "| `-f` | Match PATTERN against the full command line |\n"
                           "| `-x` | Require an exact (anchored) match |\n"
                           "| `-i` | Case-insensitive pattern match |\n"
                           "| `-c` | Print the count of matched processes |\n"
                           "| `-l` | List matches (`pid name`) without signalling |\n"
                           "| `-n` | Match only the newest (highest PID) process |\n"
                           "| `-o` | Match only the oldest (lowest PID) process |\n"
                           "| `-u USER[,USER]` | Only match processes owned by listed users |\n"
                           "| `-h`, `--help` | Show this help message |\n"
                           "\n"
                           "## Notes\n"
                           "\n"
                           "- PATTERN is an ECMAScript regular expression.\n"
                           "- The shell's own process is always excluded from matches.\n"
                           "- Matching runs against the platform's most reliable command field "
                           "(argv[0] on Linux, the command string on Darwin/Windows); `-f` is "
                           "accepted for CLI compatibility but targets the same field.\n"
                           "\n"
                           "## Examples\n"
                           "\n"
                           "| Example | Description |\n"
                           "|---|---|\n"
                           "| `pkill sleep` | Send `SIGTERM` to every process named `sleep` |\n"
                           "| `pkill -9 firefox` | Send `SIGKILL` to every firefox process |\n"
                           "| `pkill -f \"python myscript\"` | Match against the full command line |\n"
                           "| `pkill -l nginx` | List matching processes without signalling |\n"
                           "| `pkill -u alice bash` | Only signal alice's bash processes |\n" };

    constexpr auto TimeoutHelp = std::string_view {
        "# timeout\n"
        "\n"
        "Run a command with a time limit.\n"
        "\n"
        "## Usage\n"
        "\n"
        "`timeout [OPTIONS] DURATION COMMAND [ARG...]`\n"
        "\n"
        "## Options\n"
        "\n"
        "| Option | Description |\n"
        "|--------|-------------|\n"
        "| `-s SIGNAL`, `--signal=SIGNAL` | Signal to send on timeout (default: TERM) |\n"
        "| `-k DURATION`, `--kill-after=DURATION` | Send SIGKILL after grace period |\n"
        "| `--preserve-status` | Return the command's exit status on timeout |\n"
        "| `--foreground` | Don't create a separate process group |\n"
        "| `-v`, `--verbose` | Diagnose to stderr when signal is sent |\n"
        "| `-h`, `--help` | Show this help |\n"
        "\n"
        "## Duration Format\n"
        "\n"
        "A floating-point number with optional suffix: `s` (seconds, default), `m` (minutes), "
        "`h` (hours), `d` (days).\n"
        "\n"
        "## Exit Codes\n"
        "\n"
        "| Code | Meaning |\n"
        "|------|--------|\n"
        "| 124 | Command timed out |\n"
        "| 125 | timeout command itself failed |\n"
        "| 126 | Command found but not executable |\n"
        "| 127 | Command not found |\n"
        "| 128+N | Command was killed by signal N |\n"
    };

    /// What sendSignal() takes for a whole group of processes.
    [[nodiscard]] ProcessId groupOf(ProcessId leader)
    {
        return static_cast<ProcessId>(-static_cast<std::int64_t>(leader));
    }
} // namespace

// ---------------------------------------------------------------------------
// kill
// ---------------------------------------------------------------------------

namespace
{
    /// Whom an operand of `kill` names. Whether there is such a one shows when a signal is sent.
    struct KillTarget
    {
        std::string_view name; ///< As it was written.
        int number = 0;        ///< Of a process, or of a group of them if it is negative; or of a job.
        bool isJob = false;    ///< Whether it is a job, such as `%1`.
    };

    /// @return Whom an operand of `kill` names, or what is wrong with it.
    [[nodiscard]] std::expected<KillTarget, std::string> readTarget(CommandWord const& operand)
    {
        auto const name = std::string_view { operand.text };
        // A negative number is a group of processes, which only a written word names.
        if (operand.origin != WordOrigin::Written && name.starts_with('-'))
            return std::unexpected(std::format("kill: '{}' is no process", name));

        auto const isJob = name.starts_with('%');
        auto const number = parseNumber(isJob ? name.substr(1) : name);
        if (isJob && (!number || *number <= 0))
            return std::unexpected(std::format("kill: {}: invalid job specification", name));
        if (!number)
            return std::unexpected(std::format("kill: {}: invalid process id", name));
        return KillTarget { .name = name, .number = *number, .isJob = isJob };
    }

    /// Sends a signal to a process or a job.
    /// @return Nothing, or why it was not sent.
    [[nodiscard]] std::expected<void, std::string> signalTarget(Context& context,
                                                                KillTarget const& target,
                                                                int signal)
    {
        if (!target.isJob)
        {
            if (!context.processes.sendSignal(static_cast<ProcessId>(target.number), signal))
                return std::unexpected(std::format("kill: ({}) - No such process", target.number));
            return {};
        }

        auto const group = context.shell != nullptr ? context.shell->jobGroup(target.number) : std::nullopt;
        if (!group)
            return std::unexpected(std::format("kill: {}: no such job", target.name));
        if (auto const sent = context.processes.sendSignal(groupOf(*group), signal); !sent)
            return std::unexpected(std::format("kill: {}: {}", target.name, toString(sent.error())));
        // A stopped job would get these only once it goes on. One that runs does not mind.
        if (signal == SIGTERM || signal == SIGHUP)
            std::ignore = context.processes.sendSignal(groupOf(*group), SIGCONT);
        return {};
    }
} // namespace

int runKill(Context& context, std::span<CommandWord const> arguments)
{
    auto const options = kill_cmd::parseKillArgs(arguments.subspan(1));
    if (!options)
    {
        context.error(options.error());
        return 1;
    }
    if (options->showHelp)
        return renderHelp(context, KillHelp);
    if (options->listSignals)
    {
        auto output = std::string {};
        for (auto const& [number, name]: platform::namedSignals())
            output += std::format("{:2}) {:<8}", number, name);
        std::ignore = context.write(output + "\n");
        return 0;
    }

    // Nobody gets a signal if one of the words is wrong: that word may have been meant as another signal.
    auto exitCode = 0;
    auto targets = std::vector<KillTarget> {};
    for (auto const& operand: options->targets)
    {
        if (auto const target = readTarget(operand))
        {
            targets.push_back(*target);
        }
        else
        {
            context.error(target.error());
            exitCode = 1;
        }
    }
    if (exitCode != 0)
        return exitCode;

    for (auto const& target: targets)
    {
        if (auto const sent = signalTarget(context, target, options->signal); !sent)
        {
            context.error(sent.error());
            exitCode = 1;
        }
    }
    return exitCode;
}

// ---------------------------------------------------------------------------
// pkill, pgrep, pidof
//
// `-f` matches the same text as without it, since not every system tells more of a command line.
// ---------------------------------------------------------------------------

int runPkill(Context& context, std::span<CommandWord const> arguments)
{
    auto const options = pkill_cmd::parsePkillArgs(arguments.subspan(1));
    if (!options)
    {
        context.error(options.error());
        return 2;
    }
    if (options->showHelp)
        return renderHelp(context, PkillHelp);

    auto const listed = context.processList.listUnlessStopped(context.stop);
    if (!listed)
        return StoppedExitCode;
    auto const matches = process_match::filterProcesses(
        *listed,
        { .pattern = options->pattern,
          .exactMatch = options->exactMatch,
          .caseInsensitive = options->caseInsensitive,
          .userFilter = options->userFilter,
          .newestOnly = options->newestOnly,
          .oldestOnly = options->oldestOnly,
          .excludePid = static_cast<std::int64_t>(context.system.ownProcess()) });
    if (!matches)
    {
        context.error(std::format("pkill: {}", matches.error()));
        return 2;
    }
    if (matches->empty())
        return 1;

    if (options->listOnly)
    {
        auto output = std::string {};
        for (auto const& process: *matches)
            output += std::format("{} {}\n", process.pid, process.command);
        std::ignore = context.write(output);
        return 0;
    }
    if (options->countOnly)
        std::ignore = context.write(std::format("{}\n", matches->size()));

    auto exitCode = 0;
    for (auto const& process: *matches)
    {
        auto const sent = context.processes.sendSignal(static_cast<ProcessId>(process.pid), options->signal);
        if (!sent)
        {
            context.error(std::format("pkill: ({}) - {}", process.pid, toString(sent.error())));
            exitCode = 1;
        }
    }
    return exitCode;
}

int runPgrep(Context& context, std::span<CommandWord const> arguments)
{
    auto const options = pgrep_cmd::parsePgrepArgs(arguments.subspan(1));
    if (!options)
    {
        context.error(options.error());
        return 2;
    }
    if (options->showHelp)
        return renderHelp(context, PgrepHelp);

    auto const listed = context.processList.listUnlessStopped(context.stop);
    if (!listed)
        return StoppedExitCode;
    auto const matches = process_match::filterProcesses(*listed,
                                                        { .pattern = options->pattern,
                                                          .exactMatch = options->exactMatch,
                                                          .caseInsensitive = options->caseInsensitive,
                                                          .invert = options->invert,
                                                          .userFilter = options->userFilter,
                                                          .newestOnly = options->newestOnly,
                                                          .oldestOnly = options->oldestOnly });
    if (!matches)
    {
        context.error(std::format("pgrep: {}", matches.error()));
        return 2;
    }

    auto output = std::string {};
    if (options->countOnly)
    {
        output = std::to_string(matches->size());
    }
    else
    {
        for (auto const& process: *matches)
        {
            if (!output.empty())
                output += options->delimiter;
            output += options->listName ? std::format("{} {}", process.pid, process.command)
                                        : std::to_string(process.pid);
        }
    }
    if (!output.empty())
        std::ignore = context.write(output + "\n");
    return matches->empty() ? 1 : 0;
}

int runPidof(Context& context, std::span<CommandWord const> arguments)
{
    auto const options = pidof_cmd::parsePidofArgs(arguments.subspan(1));
    if (!options)
    {
        context.error(options.error());
        return 2;
    }
    if (options->showHelp)
        return renderHelp(context, PidofHelp);

    auto const listed = context.processList.listUnlessStopped(context.stop);
    if (!listed)
        return StoppedExitCode;
    auto const processes = pidof_cmd::findPids(*listed, *options, platform::nativeProcessNameMatchPolicy());
    if (processes.empty())
        return 1;
    if (options->quiet)
        return 0;

    auto output = std::string {};
    for (auto const process: processes)
    {
        if (!output.empty())
            output += options->separator;
        output += std::to_string(process);
    }
    std::ignore = context.write(output + "\n");
    return 0;
}

// ---------------------------------------------------------------------------
// timeout
// ---------------------------------------------------------------------------

namespace
{
    using Clock = std::chrono::steady_clock;

    // Exit codes of `timeout` itself.
    constexpr auto TimedOut = 124;
    constexpr auto OwnFailure = 125;
    constexpr auto CannotStart = 126;
    constexpr auto NoSuchProgram = 127;

    /// @return The exit code that tells how a program ended.
    [[nodiscard]] int exitCodeOf(platform::WaitResult const& result) noexcept
    {
        return result.signaled ? 128 + result.signal : result.exitCode;
    }

    /// The program that `timeout` runs.
    class TimedProgram
    {
      public:
        TimedProgram(Context& context, timeout::TimeoutOptions const& options, ProcessId process) noexcept:
            _context { &context },
            _options { &options },
            _process { process },
            _ending { context.processes,
                      process,
                      options.foreground ? platform::SignalReach::Process : platform::SignalReach::Group }
        {
        }

        /// Waits until the program ends. Passes on a Ctrl-C.
        /// @param seconds How long to wait at most; nothing means for ever.
        /// @return How the program ended, nothing if it still runs, or that it cannot be waited for.
        [[nodiscard]] std::expected<std::optional<platform::WaitResult>, PlatformError> waitFor(
            std::optional<double> seconds)
        {
            constexpr auto Pause = std::chrono::milliseconds { 10 };
            auto const start = Clock::now();
            while (true)
            {
                auto const mustEnd = _context->mustEnd && _context->mustEnd();
                if (mustEnd)
                    _ending.proceed();
                auto const result = _ending.look();
                if (!result)
                    return std::unexpected(result.error());
                if (!result->running)
                    return *result;
                if (seconds && Clock::now() - start >= std::chrono::duration<double> { *seconds })
                    return std::nullopt;
                if (!mustEnd)
                    passOnInterrupt();
                std::this_thread::sleep_for(Pause);
            }
        }

        /// Tells the shell how the program ended.
        /// @return The exit code that says the same.
        [[nodiscard]] int report(platform::WaitResult const& result) const
        {
            auto const exitCode = _wasForced ? 128 + SIGINT : exitCodeOf(result);
            if (_context->shell != nullptr)
                _context->shell->childEnded(result, exitCode);
            return exitCode;
        }

        /// Sends a signal.
        /// @param name What `-v` calls it.
        /// @return Whether it was sent.
        [[nodiscard]] bool send(int signal, std::string_view name) const
        {
            if (_options->verbose)
                _context->error(
                    std::format("timeout: sending {} to command '{}'", name, _options->command.front().text));
            if (!_context->processes.sendSignal(_process, signal))
                return false;
            // A program that tried to read from the terminal in the background is stopped, and gets no other
            // signal before it goes on.
            if (signal != SIGKILL && signal != SIGCONT)
                std::ignore = _context->processes.sendSignal(_process, SIGCONT);
            return true;
        }

      private:
        /// Sends each Ctrl-C to the program. In a group of its own it gets none from the terminal.
        ///
        /// The program decides what that means: if it ends, it is reported as every other end. Only where it
        /// might not notice, a further press ends it by force, see forcingInterrupt().
        void passOnInterrupt()
        {
            // While `stop` keeps saying yes, that is one press.
            auto const isPressed = _context->stop();
            auto const isNew = !std::exchange(_wasPressed, isPressed) && isPressed;
            if (_options->foreground || !isNew)
                return;

            auto& processes = _context->processes;
            if (++_presses == processes.forcingInterrupt())
            {
                _wasForced = true;
                std::ignore = processes.sendSignal(_process, SIGKILL);
                return;
            }
            // Windows knows no groups of this kind, but there the process stands for its console group.
            auto const isGroup = processes.sendSignal(groupOf(_process), SIGINT).has_value();
            if (!isGroup)
                std::ignore = processes.sendSignal(_process, SIGINT);
            std::ignore = processes.sendSignal(isGroup ? groupOf(_process) : _process, SIGCONT);
        }

        Context* _context;
        timeout::TimeoutOptions const* _options;
        ProcessId _process;
        platform::ProcessEnding _ending; ///< For Context::mustEnd.
        int _presses = 0;                ///< How often Ctrl-C was pressed.
        bool _wasPressed = false;        ///< What `stop` said last.
        bool _wasForced = false;
    };

    /// Starts the program with the streams and variables of the command.
    /// @return Its process, or the exit code of the command after an error, which is reported.
    [[nodiscard]] std::expected<ProcessId, int> startProgram(Context& context,
                                                             timeout::TimeoutOptions const& options)
    {
        auto const& name = options.command.front().text;
        // A PATH among the variables decides the search, as it decides what the program sees.
        auto const environment = platform::OverlayEnvironment { context.environment, context.variables };
        auto const program = platform::findProgram(environment, context.files, name);
        if (!program)
        {
            auto const isMissing = program.error() == platform::ProgramSearchError::NotFound;
            context.error(
                std::format("timeout: {}: {}", name, isMissing ? "command not found" : "not executable"));
            return std::unexpected(isMissing ? NoSuchProgram : CannotStart);
        }

        auto config = platform::SpawnConfig {};
        config.program = *program;
        config.arguments = textsOf(std::span { options.command }.subspan(1));
        config.stdinFd = context.input;
        config.stdoutFd = context.output;
        config.stderrFd = context.errors;
        config.environmentOverlay = context.variables;
        if (!options.foreground)
            config.markBackgroundGroup();

        auto const process = context.processes.spawn(config);
        if (process)
            return *process;
        context.error(std::format("timeout: failed to spawn {}: {}", name, toString(process.error())));
        switch (process.error())
        {
            case PlatformError::ExecFailed: return std::unexpected(CannotStart);
            case PlatformError::ProgramNotFound: return std::unexpected(NoSuchProgram);
            default: return std::unexpected(OwnFailure);
        }
    }
} // namespace

int runTimeout(Context& context, std::span<CommandWord const> arguments)
{
    auto options = timeout::parseTimeoutArgs(arguments.subspan(1));
    if (!options)
    {
        context.error(options.error());
        return OwnFailure;
    }
    if (options->showHelp)
        return renderHelp(context, TimeoutHelp);
    if (context.childGroup != ChildGroup::Own)
        options->foreground = context.childGroup == ChildGroup::Shared;

    auto const process = startProgram(context, *options);
    if (!process)
        return process.error();
    auto program = TimedProgram { context, *options, *process };
    // Before the program exists, the terminal gives a Ctrl-C only to this command. Since then both have got
    // it, and this cannot tell which it was. So the program can get one twice here, which is better than
    // never.
    if (context.childGroup == ChildGroup::Shared && context.stop())
        std::ignore = context.processes.sendSignal(*process, SIGINT);

    // 0 means without a limit.
    auto const limit =
        options->durationSeconds == 0.0 ? std::nullopt : std::optional { options->durationSeconds };
    auto ended = program.waitFor(limit);
    if (!ended)
        return OwnFailure;
    if (*ended)
        return program.report(**ended);

    if (!program.send(options->signal, std::format("signal {}", options->signal)))
        return OwnFailure;
    if (options->killAfterSeconds > 0.0)
    {
        ended = program.waitFor(options->killAfterSeconds);
        if (!ended)
            return OwnFailure;
        if (!*ended && !program.send(SIGKILL, "SIGKILL"))
            return OwnFailure;
    }
    if (!*ended)
        ended = program.waitFor(std::nullopt);
    if (!ended || !*ended)
        return OwnFailure;
    return options->preserveStatus ? program.report(**ended) : TimedOut;
}

} // namespace endo::commands
