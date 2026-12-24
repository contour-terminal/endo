// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file Jobs.hpp
/// @brief Pipelines that can be stopped, continued and run in the background: `jobs`, `fg`, `bg`, `wait`.

#include <core/platform/Types.hpp>

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <commands/CommandError.hpp>
#include <commands/Pipeline.hpp>
#include <platform/Process.hpp>

namespace endo::commands
{

struct Ending;
struct JobPlan;

/// Settings of a terminal, such as whether it echoes keys. Only the JobTerminal that made them can read them.
class TerminalMode
{
  public:
    TerminalMode() = default;
    TerminalMode(TerminalMode const&) = delete;
    TerminalMode(TerminalMode&&) = delete;
    TerminalMode& operator=(TerminalMode const&) = delete;
    TerminalMode& operator=(TerminalMode&&) = delete;
    virtual ~TerminalMode() = default;
};

/// The terminal that endo and its jobs take turns with. See nativeJobTerminal() for the one of the system.
class JobTerminal
{
  public:
    JobTerminal() = default;
    JobTerminal(JobTerminal const&) = delete;
    JobTerminal(JobTerminal&&) = delete;
    JobTerminal& operator=(JobTerminal const&) = delete;
    JobTerminal& operator=(JobTerminal&&) = delete;
    virtual ~JobTerminal() = default;

    /// @return The terminal, for platform::SpawnConfig::foregroundTerminal.
    [[nodiscard]] virtual core::platform::NativeHandle handle() const = 0;

    /// Gives the terminal to a job. Only that can then read from it, and gets Ctrl-C and Ctrl-Z.
    /// @param group The process group of the job.
    virtual void giveTo(core::platform::ProcessId group) = 0;

    /// Gives the terminal back to the process group of endo, and makes it blocking again if a job has
    /// changed that. A stopped job that goes on later finds it blocking.
    virtual void takeBack() = 0;

    /// @return The current settings, or null if the system does not tell.
    [[nodiscard]] virtual std::unique_ptr<TerminalMode> mode() const = 0;

    /// @return Whether it collects whole lines, as it does unless a program such as an editor has taken over
    ///         the screen. Can be called in any thread.
    [[nodiscard]] virtual bool readsLines() const { return true; }

    /// @param mode Settings that mode() of this object returned.
    virtual void setMode(TerminalMode const& mode) = 0;
};

/// How endo and a job agree about Ctrl-C, see Services.
struct InterruptSource
{
    std::function<Interrupt()> take; ///< Services::takeInterrupt.
    std::function<void()> note;      ///< Services::noteInterrupt; can be empty.
};

/// What a job is doing.
enum class JobState : std::uint8_t
{
    Running, ///< No stage is stopped, and not all have ended.
    Stopped, ///< At least one stage is stopped, so the job does not end before it is continued.
    Ended,   ///< All stages have ended.
};

/// Which job commands without a number mean.
enum class JobMark : std::uint8_t
{
    None,
    Current,  ///< The one that was stopped, continued or started last: `+`.
    Previous, ///< The one before: `-`.
};

/// A job as `jobs` shows it.
struct JobInfo
{
    int number = 0;                                                     ///< Counted from 1.
    core::platform::ProcessId group = core::platform::InvalidProcessId; ///< Its process group.
    std::string text;                                                   ///< What the user wrote.
    JobState state = JobState::Running;                                 ///< What it is doing.
    JobMark mark = JobMark::None;                                       ///< Whether it is the current one.
    std::optional<CommandError> error = std::nullopt;                   ///< If it has ended and failed.
};

/// How the last pipeline in the foreground ended or stopped, if a signal did that.
struct SignaledEnd
{
    std::int64_t code = 0;  ///< The code of its error.
    int signal = 0;         ///< The signal.
    bool isStopped = false; ///< Whether it is only stopped.
    bool operator==(SignaledEnd const&) const = default;
};

/// The jobs of a session.
///
/// A job is a process group with one process for each stage. Built-in commands run in processes of endo, see
/// runBuiltinProcess(). A thread waits for each process, so nobody else may do that: a handler of `SIGCHLD`
/// must not wait for any child it finds.
///
/// What the caller has buffered for the standard output has to be written before anything here waits.
///
/// Not safe to use from several threads at once, except groupOf() while start() or another function waits.
class Jobs
{
  public:
    /// @param processes Starts programs and sends signals. Must live as long as the process, since threads
    ///        wait with it as long as the programs run.
    /// @param terminal What jobs in the foreground own. Must outlive this object. Null if there is none whose
    ///        jobs can be stopped, as on Windows; pipelines in the foreground are no jobs then.
    Jobs(platform::ProcessManager& processes, JobTerminal* terminal);
    ~Jobs();
    Jobs(Jobs const&) = delete;
    Jobs(Jobs&&) = delete;
    Jobs& operator=(Jobs const&) = delete;
    Jobs& operator=(Jobs&&) = delete;

    /// @return Whether a pipeline in the foreground can be stopped, and so has to be a job.
    [[nodiscard]] bool canStop() const noexcept { return _terminal != nullptr; }

    /// Starts a job, and waits for it if it is in the foreground. Only run() calls this.
    /// @param plan What to start.
    /// @param interrupts Asked while this waits.
    /// @return As run() does.
    [[nodiscard]] PipelineResult start(JobPlan plan, InterruptSource const& interrupts);

    /// `fg`: continues a job in the foreground and waits for it.
    /// @param number The job; the current one if there is no number.
    /// @param interrupts Asked while this waits.
    /// @return As run() does, or an error if there is no such job.
    [[nodiscard]] PipelineResult continueInForeground(std::optional<int> number,
                                                      InterruptSource const& interrupts);

    /// `bg`: continues a stopped job in the background.
    /// @param number The job; the current one if there is no number.
    /// @return The job, or an error if there is no such job, or if it is not stopped.
    [[nodiscard]] std::expected<JobInfo, CommandError> continueInBackground(std::optional<int> number);

    /// `wait N`: waits until a job ends or is stopped. Ctrl-C ends the waiting, not the job. A job that has
    /// ended is forgotten, and takeNews() does not report it.
    /// @param number The job.
    /// @param interrupts Asked while this waits.
    /// @return As run() does, or an error if there is no such job.
    [[nodiscard]] PipelineResult wait(int number, InterruptSource const& interrupts);

    /// `wait`: waits until each job has ended or is stopped. takeNews() still reports them.
    /// @param interrupts Asked while this waits.
    /// @return An empty text, also if jobs have failed; or how Ctrl-C ended the waiting.
    [[nodiscard]] PipelineResult waitForAll(InterruptSource const& interrupts);

    /// Tells all jobs that the terminal is gone, as other shells do: SIGHUP, and stopped ones go on so that
    /// they can end. One that ignores the signal, as with `nohup`, lives on.
    void hangUp() const;

    /// Notes how a pipeline in the foreground has ended, for takeSignaledEnd(). Also called for one that is
    /// no job, as without job control.
    /// @param endings Those of its stages; each has one.
    void noteEnd(std::span<std::optional<Ending> const> endings);

    /// @return How the last pipeline in the foreground ended, once; nothing if no signal did that.
    [[nodiscard]] std::optional<SignaledEnd> takeSignaledEnd() { return std::exchange(_signaledEnd, {}); }

    /// `jobs`.
    /// @return All jobs by their numbers, also those that have ended and were not reported yet.
    [[nodiscard]] std::vector<JobInfo> list() const;

    /// What to tell the user before the next prompt. Forgets the jobs that have ended.
    /// @return The jobs that were started in the background, stopped, continued or have ended since the last
    ///         call, except for what the user has seen happen in the foreground.
    [[nodiscard]] std::vector<JobInfo> takeNews();

    /// @param number A job.
    /// @return Its process group, or nothing if there is no such job or all of its processes have ended.
    [[nodiscard]] std::optional<core::platform::ProcessId> groupOf(int number) const;

  private:
    struct Job;
    class TerminalTurn;
    enum class Outcome : std::uint8_t;

    [[nodiscard]] Job* find(int number) const;
    [[nodiscard]] std::expected<Job*, CommandError> select(std::optional<int> number) const;
    [[nodiscard]] JobInfo describe(Job const& job) const;

    /// Starts the stages of a job.
    /// @return The error of the last one that the system did not start, if there is one.
    [[nodiscard]] std::optional<CommandError> startStages(Job& job, JobPlan& plan);

    /// Lets a job that has the terminal run until it ends or stops, and takes the terminal back.
    [[nodiscard]] PipelineResult finishInForeground(std::unique_ptr<Job> job,
                                                    TerminalTurn& turn,
                                                    InterruptSource const& interrupts);

    /// Waits for a job that has the terminal.
    [[nodiscard]] Outcome watch(Job& job, InterruptSource const& interrupts) const;

    /// Waits for a job in the background until it ends or stops.
    [[nodiscard]] Outcome await(Job const& job, InterruptSource const& interrupts) const;

    /// Lets the stopped processes of a job go on.
    void resume(Job& job) const;

    /// Takes a job out of the table.
    std::unique_ptr<Job> extract(Job const& job);

    /// Puts a job into the table, with the next number if it has none, and makes it the current one.
    Job& insert(std::unique_ptr<Job> job);

    platform::ProcessManager* _processes;    ///< Never null.
    JobTerminal* _terminal;                  ///< Null without a terminal.
    std::vector<std::unique_ptr<Job>> _jobs; ///< By their numbers.
    std::optional<SignaledEnd> _signaledEnd; ///< See takeSignaledEnd().
    std::uint64_t _lastUse = 0;              ///< Counts which job is the current one.
};

} // namespace endo::commands
