// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstddef>
#include <format>
#include <mutex>
#include <ranges>
#include <span>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>

#include <commands/Endings.hpp>
#include <commands/JobPlan.hpp>
#include <commands/Jobs.hpp>
#include <commands/SystemText.hpp>
#include <platform/PosixCompat.hpp>

namespace endo::commands
{

namespace
{
    using core::platform::ProcessId;

    /// The code of the error if a job is stopped, the same on every system: 128 plus the number that SIGTSTP
    /// has on Linux.
    constexpr auto StoppedJob = std::int64_t { 148 };

    /// The code of an error if there is no such job.
    constexpr auto NoSuchJob = 1;

    /// How often a waiting endo asks for Ctrl-C. It learns at once of what a job does.
    constexpr auto InterruptInterval = std::chrono::milliseconds { 50 };

    /// How long the other stages may take to stop once one is stopped. Programs such as `less` restore the
    /// terminal first.
    constexpr auto StopPatience = std::chrono::milliseconds { 500 };

    /// How often to look whether somebody else lets a stopped process go on.
    constexpr auto ContinueInterval = std::chrono::milliseconds { 200 };

    /// The process of a stage.
    struct StageProcess
    {
        ProcessId id = core::platform::InvalidProcessId; ///< Invalid if the stage has none.
        int stopSignal = 0;                              ///< What it is stopped by; 0 if it runs.
        std::size_t look = 0; ///< The JobProgress::wantedLook that was the last one when it was looked at.
    };

    /// What a job shares with the threads that wait for its processes. They can live longer than all else.
    struct JobProgress
    {
        std::mutex mutex;                   ///< Guards what follows.
        std::condition_variable hasChanged; ///< Something has started, stopped or ended.
        bool isStarted = false;             ///< Whether the processes are known.
        std::size_t changes = 0;            ///< Counts what has stopped or ended.
        std::size_t wantedLook = 0; ///< Counts who wants to know at once whether stopped processes go on.
        std::vector<StageProcess> processes;                ///< By their stages.
        std::vector<std::optional<Ending>> endings;         ///< By their stages, of those that have ended.
        ProcessId group = core::platform::InvalidProcessId; ///< Invalid if no process has started.

        // These do not change.
        std::vector<StageSummary> stages;
        ClosedPipeRule closedPipeRule = ClosedPipeRule::Signal;
        platform::ProcessManager* manager = nullptr; ///< Never null. Outlives all threads.

        // For all of these, the mutex has to be held.

        /// @return The processes that have not ended.
        [[nodiscard]] auto living() const
        {
            return std::views::zip(processes, endings)
                   | std::views::filter([](auto const& entry) { return !std::get<1>(entry).has_value(); })
                   | std::views::elements<0>;
        }

        [[nodiscard]] JobState state() const
        {
            if (std::ranges::all_of(endings, [](auto const& ending) { return ending.has_value(); }))
                return JobState::Ended;
            for (auto const& process: living())
                if (process.stopSignal != 0)
                    return JobState::Stopped;
            return JobState::Running;
        }

        /// @param wanted A value of wantedLook.
        /// @return Whether a process was still stopped when it was looked at after that.
        [[nodiscard]] bool isStoppedSince(std::size_t wanted) const
        {
            return std::ranges::any_of(living(), [&](StageProcess const& process) {
                return process.stopSignal != 0 && process.look >= wanted;
            });
        }

        /// @return Whether no process runs.
        [[nodiscard]] bool isAtRest() const
        {
            for (auto const& process: living())
                if (process.stopSignal == 0)
                    return false;
            return true;
        }

        /// Sends a signal to the whole job, unless all of its processes are known to have ended.
        ///
        /// The last one can have ended an instant ago, between wait() and the note about it in follow(). The
        /// signal then reaches nobody: the system does not give the number of the group to others so soon.
        void send(int signal) const
        {
            if (group == core::platform::InvalidProcessId || living().empty())
                return;
            auto const everybody = static_cast<ProcessId>(-static_cast<std::int64_t>(group));
            if (manager->sendSignal(everybody, signal))
                return;
            // Windows knows such groups only to end them.
            for (auto const& process: living())
                std::ignore = manager->sendSignal(process.id, signal);
        }

        /// Lets all processes go on.
        void resume()
        {
            for (auto& process: processes)
                process.stopSignal = 0;
            send(SIGCONT);
            hasChanged.notify_all();
        }
    };

    /// Lets the threads of a job begin once this is gone, whether its processes have started or an exception
    /// came in between. They would wait for ever otherwise.
    class StartNotice
    {
      public:
        explicit StartNotice(JobProgress& progress) noexcept: _progress { &progress } {}

        ~StartNotice()
        {
            {
                auto const lock = std::scoped_lock { _progress->mutex };
                _progress->isStarted = true;
            }
            _progress->hasChanged.notify_all();
        }

        StartNotice(StartNotice const&) = delete;
        StartNotice(StartNotice&&) = delete;
        StartNotice& operator=(StartNotice const&) = delete;
        StartNotice& operator=(StartNotice&&) = delete;

      private:
        JobProgress* _progress;
    };

    /// Waits for the process of a stage until it has ended, and notes what becomes of it.
    void follow(JobProgress& job, std::size_t index)
    {
        auto lock = std::unique_lock { job.mutex };
        // As long as nobody waits for the first process, the others can join its group.
        job.hasChanged.wait(lock, [&] { return job.isStarted; });
        auto const process = job.processes[index].id;
        while (process != core::platform::InvalidProcessId && !job.endings[index])
        {
            auto& stage = job.processes[index];
            // Somebody else can let a stopped process go on, which only a repeated look tells everywhere.
            job.hasChanged.wait_for(
                lock, ContinueInterval, [&] { return stage.stopSignal == 0 || stage.look < job.wantedLook; });
            auto const flags = stage.stopSignal == 0
                                   ? platform::WaitFlags { platform::WaitFlag::Untraced }
                                   : platform::WaitFlags { platform::WaitFlag::Untraced }
                                         | platform::WaitFlag::Continued | platform::WaitFlag::NoHang;
            auto const look = job.wantedLook;
            lock.unlock();
            auto const result = job.manager->wait(process, flags);
            lock.lock();
            if (std::exchange(stage.look, look) != look)
                job.hasChanged.notify_all();
            if (result && result->running)
                continue;
            if (result && result->stopped)
            {
                job.processes[index].stopSignal = result->signal;
            }
            else if (result && result->continued)
            {
                // Not only `fg` and `bg` do that, but everybody who sends the signal.
                job.processes[index].stopSignal = 0;
            }
            else
            {
                auto ending = result ? endingOfProgram(job.stages[index], *result, job.closedPipeRule)
                                     : unknownEnding(job.stages[index].name);
                if (result)
                {
                    // Endo cannot know whether the key was pressed, so only the signal itself counts.
                    ending.wasInterrupted = result->signaled ? result->signal == InterruptSignal
                                                             : result->exitCode == WindowsInterrupted;
                    ending.wasSignaled = result->signaled;
                    ending.exitTime = result->exitTime;
                }
                noteEnding(job.endings, index, std::move(ending));
            }
            ++job.changes;
            job.hasChanged.notify_all();
        }
    }

    CommandError stoppedError(std::string_view text)
    {
        return CommandError { .code = StoppedJob, .message = std::format("'{}' was stopped", text) };
    }

    /// @param later How many jobs were used after this one.
    JobMark markOf(std::ptrdiff_t later)
    {
        switch (later)
        {
            case 0: return JobMark::Current;
            case 1: return JobMark::Previous;
            default: return JobMark::None;
        }
    }

    /// The result of a job that has ended.
    PipelineResult resultOf(std::span<std::optional<Ending> const> endings)
    {
        if (auto error = errorOf(endings))
            return *std::move(error);
        return std::string {};
    }
} // namespace

struct Jobs::Job
{
    std::shared_ptr<JobProgress> progress; ///< Never null.
    std::string text;                      ///< What the user wrote.
    TemporaryFile input;                ///< What the first stage reads, if the system still needs its name.
    int number = 0;                     ///< 0 until it is in the table.
    std::uint64_t lastUse = 0;          ///< The current job has the largest.
    std::unique_ptr<TerminalMode> mode; ///< The settings of the terminal when it was stopped, or null.
    std::optional<JobState> told;       ///< What the user knows of it.
};

/// The time in which a job owns the terminal. Endo has it again in the end, also after an exception.
class Jobs::TerminalTurn
{
  public:
    /// What becomes of the settings that the job has made.
    enum class Settings : std::uint8_t
    {
        Undo,
        Keep,
    };

    /// @param terminal The terminal, which endo still owns; null if the job does not get it.
    explicit TerminalTurn(JobTerminal* terminal):
        _terminal { terminal }, _shellMode { terminal != nullptr ? terminal->mode() : nullptr }
    {
    }

    ~TerminalTurn() { end(Settings::Undo); }

    TerminalTurn(TerminalTurn const&) = delete;
    TerminalTurn(TerminalTurn&&) = delete;
    TerminalTurn& operator=(TerminalTurn const&) = delete;
    TerminalTurn& operator=(TerminalTurn&&) = delete;

    /// Takes the terminal back. Does nothing the second time.
    void end(Settings settings)
    {
        auto* const terminal = std::exchange(_terminal, nullptr);
        if (terminal == nullptr)
            return;
        terminal->takeBack();
        if (_shellMode && settings == Settings::Undo)
            terminal->setMode(*_shellMode);
    }

  private:
    JobTerminal* _terminal; ///< Null once the turn is over.
    std::unique_ptr<TerminalMode> _shellMode;
};

/// Why waiting for a job is over.
enum class Jobs::Outcome : std::uint8_t
{
    Ended,
    Stopped,
    Interrupted, ///< By Ctrl-C.
    Abandoned,   ///< By Ctrl-C during cleanup.
};

Jobs::Jobs(platform::ProcessManager& processes, JobTerminal* terminal):
    _processes { &processes }, _terminal { terminal }
{
}

Jobs::~Jobs() = default;

PipelineResult Jobs::start(JobPlan plan, InterruptSource const& interrupts)
{
    auto job = std::make_unique<Job>();
    job->progress = std::make_shared<JobProgress>();
    job->text = toValidUtf8(std::move(plan.text));
    job->input = std::move(plan.input);
    auto& progress = *job->progress;
    progress.processes.resize(plan.stages.size());
    progress.endings.resize(plan.stages.size());
    for (auto const& stage: plan.stages)
        progress.stages.push_back(stage.summary);
    progress.closedPipeRule = plan.closedPipeRule;
    progress.manager = _processes;

    auto turn = TerminalTurn { plan.placement == Placement::Foreground ? _terminal : nullptr };
    auto failure = std::optional<CommandError> {};
    auto notice = std::optional<StartNotice> { std::in_place, progress };
    // First, since a process that nobody waits for would never be known to have ended.
    try
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, plan.stages.size()))
            plan.startThread([shared = job->progress, index] { follow(*shared, index); }).detach();
    }
    catch (std::system_error const& error)
    {
        failure = CommandError { .code = NotStarted,
                                 .message = toValidUtf8(
                                     std::format("cannot start the commands: {}", error.code().message())) };
    }

    auto notStartedLast = std::optional<CommandError> {};
    if (!failure)
        notStartedLast = startStages(*job, plan);
    notice.reset();
    if (failure)
        return *failure;

    job->input.remove();
    if (plan.placement == Placement::Foreground)
        return finishInForeground(std::move(job), turn, interrupts);
    // Without any process there is nothing to wait for. Else the others run on.
    if (job->progress->group != core::platform::InvalidProcessId)
        insert(std::move(job));
    return notStartedLast ? PipelineResult { *std::move(notStartedLast) } : std::string {};
}

std::optional<CommandError> Jobs::startStages(Job& job, JobPlan& plan)
{
    auto& progress = *job.progress;
    auto last = std::optional<CommandError> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, plan.stages.size()))
    {
        auto& stage = plan.stages[index];
        if (!stage.config)
            continue;
        auto& config = *stage.config;
        auto const isFirst = progress.group == core::platform::InvalidProcessId;
        config.markBackgroundGroup();
        if (!isFirst)
            config.processGroup = progress.group;
        if (plan.placement == Placement::Foreground)
        {
            config.newConsoleProcessGroup = false;
            if (isFirst && _terminal != nullptr)
                config.foregroundTerminal = _terminal->handle();
        }
        auto const process = _processes->spawn(config);
        // The process has its own copies. With these open, the stages around it would not learn that it has
        // ended.
        stage.streams.reset();

        auto const lock = std::scoped_lock { progress.mutex };
        if (!process)
        {
            auto ending = notStarted(stage.summary.name, process.error());
            last = ending.error;
            noteEnding(progress.endings, index, std::move(ending));
            continue;
        }
        progress.processes[index].id = *process;
        if (isFirst)
            progress.group = *process;
    }
    // The programs start in the directory from before.
    for (auto const index: std::views::iota(std::size_t { 0 }, plan.stages.size()))
    {
        auto& stage = plan.stages[index];
        if (stage.config)
            continue;
        auto ending = stage.runHere();
        stage.runHere = {}; // It keeps the streams open.
        auto const lock = std::scoped_lock { progress.mutex };
        noteEnding(progress.endings, index, std::move(ending));
    }
    return last;
}

void Jobs::noteEnd(std::span<std::optional<Ending> const> endings)
{
    _signaledEnd.reset();
    auto const error = errorOf(endings);
    if (!error)
        return;
    for (auto const& ending: endings)
        if (ending->wasSignaled && ending->hasFailed && ending->error.code == error->code)
            _signaledEnd = { .code = error->code, .signal = static_cast<int>(error->code) - SignalBase };
}

PipelineResult Jobs::finishInForeground(std::unique_ptr<Job> job,
                                        TerminalTurn& turn,
                                        InterruptSource const& interrupts)
{
    auto const outcome = watch(*job, interrupts);
    _signaledEnd.reset();
    if (outcome == Outcome::Stopped)
        _signaledEnd = { .code = StoppedJob, .signal = SIGTSTP, .isStopped = true };
    auto result = PipelineResult {};
    auto wasInterrupted = false;
    auto settings = TerminalTurn::Settings::Undo;
    if (outcome == Outcome::Ended)
    {
        auto const lock = std::scoped_lock { job->progress->mutex };
        result = resultOf(job->progress->endings);
        noteEnd(job->progress->endings);
        wasInterrupted = std::ranges::any_of(job->progress->endings,
                                             [](auto const& ending) { return ending->wasInterrupted; });
        // Only programs that end well may change the settings for good, as `stty` does. In front of `| head`,
        // one can be ended by a signal although the pipeline has not failed.
        auto const wasSignaled = std::ranges::any_of(job->progress->endings,
                                                     [](auto const& ending) { return ending->wasSignaled; });
        if (std::holds_alternative<std::string>(result) && !wasSignaled)
            settings = TerminalTurn::Settings::Keep;
    }
    else if (_terminal != nullptr)
    {
        job->mode = _terminal->mode();
    }
    turn.end(settings);

    if (outcome == Outcome::Ended)
    {
        auto press = Interrupt::Noted;
        if (wasInterrupted && interrupts.note)
            interrupts.note();
        // One that no program has seen is still there: it came right before or after the job had the
        // terminal.
        if (!wasInterrupted || interrupts.note)
            press = interrupts.take();
        switch (press)
        {
            case Interrupt::Abandon: return Abandoned {};
            case Interrupt::Noted:
            case Interrupt::End: return Stopped {};
            case Interrupt::None: return result;
        }
    }
    auto const& kept = insert(std::move(job));
    return outcome == Outcome::Stopped ? PipelineResult { stoppedError(kept.text) } : Abandoned {};
}

Jobs::Outcome Jobs::watch(Job& job, InterruptSource const& interrupts) const
{
    auto& progress = *job.progress;
    auto lock = std::unique_lock { progress.mutex };
    auto wasTooEarly = false;
    auto stopDeadline = std::optional<std::chrono::steady_clock::time_point> {};
    while (true)
    {
        auto const changes = progress.changes;
        auto const state = progress.state();
        if (state == JobState::Ended)
            return Outcome::Ended;
        if (state == JobState::Running)
            stopDeadline.reset();
        // The first program can use the terminal an instant before it gets it.
        auto const isTooEarly =
            !wasTooEarly && std::ranges::any_of(progress.processes, [](StageProcess const& process) {
                return process.stopSignal == SIGTTIN || process.stopSignal == SIGTTOU;
            });
        if (isTooEarly)
        {
            wasTooEarly = true;
            progress.resume();
            continue;
        }
        if (state == JobState::Stopped)
        {
            if (progress.isAtRest())
                return Outcome::Stopped;
            // A program can stop only itself, or ignore the key. The others would wait for it, and endo for
            // them.
            auto const now = std::chrono::steady_clock::now();
            if (!stopDeadline)
                stopDeadline = now + StopPatience;
            else if (now >= *stopDeadline)
                progress.send(SIGSTOP);
        }

        lock.unlock();
        auto const press = interrupts.take();
        lock.lock();
        if (press == Interrupt::Abandon)
            return Outcome::Abandoned;
        // One from before the job got the terminal, or one that somebody sent to endo.
        if (press == Interrupt::Noted)
            progress.send(SIGINT);
        progress.hasChanged.wait_for(lock, InterruptInterval, [&] { return progress.changes != changes; });
    }
}

Jobs::Outcome Jobs::await(Job const& job, InterruptSource const& interrupts) const
{
    auto& progress = *job.progress;
    auto lock = std::unique_lock { progress.mutex };
    // `kill %1` right before this can have let the job go on, so what is known of a stop may be out of date.
    auto const look = ++progress.wantedLook;
    progress.hasChanged.notify_all();
    auto const isOver = [&] {
        return progress.state() == JobState::Ended || progress.isStoppedSince(look);
    };
    while (true)
    {
        if (isOver())
            return progress.state() == JobState::Ended ? Outcome::Ended : Outcome::Stopped;
        lock.unlock();
        auto const press = interrupts.take();
        lock.lock();
        if (press != Interrupt::None)
            return press == Interrupt::Abandon ? Outcome::Abandoned : Outcome::Interrupted;
        progress.hasChanged.wait_for(lock, InterruptInterval, isOver);
    }
}

PipelineResult Jobs::continueInForeground(std::optional<int> number, InterruptSource const& interrupts)
{
    auto const selected = select(number);
    if (!selected)
        return selected.error();
    auto job = extract(**selected);
    auto turn = TerminalTurn { _terminal };
    {
        auto const lock = std::scoped_lock { job->progress->mutex };
        // A Ctrl-C from before was not meant for this command.
        for (auto& ending: job->progress->endings)
            if (ending)
                ending->wasInterrupted = false;
        auto const hasEnded = job->progress->state() == JobState::Ended;
        if (!hasEnded && _terminal != nullptr)
        {
            // Before it goes on, so that it finds the terminal as it left it.
            _terminal->giveTo(job->progress->group);
            if (job->mode)
                _terminal->setMode(*job->mode);
        }
        if (!hasEnded)
            job->progress->resume();
    }
    job->mode.reset();
    job->told.reset();
    return finishInForeground(std::move(job), turn, interrupts);
}

std::expected<JobInfo, CommandError> Jobs::continueInBackground(std::optional<int> number)
{
    auto const selected = select(number);
    if (!selected)
        return std::unexpected(selected.error());
    auto& job = **selected;
    {
        auto const lock = std::scoped_lock { job.progress->mutex };
        if (job.progress->state() != JobState::Stopped)
            return std::unexpected(CommandError {
                .code = NoSuchJob, .message = std::format("job {} is not stopped", job.number) });
        job.progress->resume();
    }
    job.told.reset();
    job.lastUse = ++_lastUse;
    return describe(job);
}

PipelineResult Jobs::wait(int number, InterruptSource const& interrupts)
{
    auto const selected = select(number);
    if (!selected)
        return selected.error();
    auto& job = **selected;
    switch (await(job, interrupts))
    {
        case Outcome::Stopped: return stoppedError(job.text);
        case Outcome::Interrupted: return Stopped {};
        case Outcome::Abandoned: return Abandoned {};
        case Outcome::Ended: break;
    }
    auto const ended = extract(job);
    auto const lock = std::scoped_lock { ended->progress->mutex };
    return resultOf(ended->progress->endings);
}

PipelineResult Jobs::waitForAll(InterruptSource const& interrupts)
{
    for (auto const& job: _jobs)
    {
        auto const outcome = await(*job, interrupts);
        if (outcome == Outcome::Interrupted)
            return Stopped {};
        if (outcome == Outcome::Abandoned)
            return Abandoned {};
    }
    return std::string {};
}

void Jobs::hangUp() const
{
#if !defined(_WIN32)
    for (auto const& job: _jobs)
    {
        auto const lock = std::scoped_lock { job->progress->mutex };
        job->progress->send(SIGHUP);
        job->progress->send(SIGCONT);
    }
#endif
}

std::vector<JobInfo> Jobs::list() const
{
    auto result = std::vector<JobInfo> {};
    for (auto const& job: _jobs)
        result.push_back(describe(*job));
    return result;
}

std::vector<JobInfo> Jobs::takeNews()
{
    auto news = std::vector<JobInfo> {};
    for (auto const& job: _jobs)
    {
        auto info = describe(*job);
        if (job->told == info.state)
            continue;
        job->told = info.state;
        news.push_back(std::move(info));
    }
    std::erase_if(_jobs, [](auto const& job) { return job->told == JobState::Ended; });
    return news;
}

std::optional<ProcessId> Jobs::groupOf(int number) const
{
    auto const* const job = find(number);
    if (job == nullptr)
        return std::nullopt;
    auto const lock = std::scoped_lock { job->progress->mutex };
    if (job->progress->state() == JobState::Ended)
        return std::nullopt;
    return job->progress->group;
}

Jobs::Job* Jobs::find(int number) const
{
    auto const found = std::ranges::find(_jobs, number, [](auto const& job) { return job->number; });
    return found == _jobs.end() ? nullptr : found->get();
}

std::expected<Jobs::Job*, CommandError> Jobs::select(std::optional<int> number) const
{
    if (number)
    {
        if (auto* const job = find(*number))
            return job;
        return std::unexpected(
            CommandError { .code = NoSuchJob, .message = std::format("there is no job {}", *number) });
    }
    if (_jobs.empty())
        return std::unexpected(CommandError { .code = NoSuchJob, .message = "there is no job" });
    return std::ranges::max_element(_jobs, {}, [](auto const& job) { return job->lastUse; })->get();
}

JobInfo Jobs::describe(Job const& job) const
{
    auto const later =
        std::ranges::count_if(_jobs, [&](auto const& other) { return other->lastUse > job.lastUse; });
    auto info = JobInfo { .number = job.number, .text = job.text, .mark = markOf(later) };
    auto const lock = std::scoped_lock { job.progress->mutex };
    info.group = job.progress->group;
    info.state = job.progress->state();
    if (info.state == JobState::Ended)
        info.error = errorOf(job.progress->endings);
    return info;
}

std::unique_ptr<Jobs::Job> Jobs::extract(Job const& job)
{
    auto const found =
        std::ranges::find(_jobs, &job, [](auto const& each) { return static_cast<Job const*>(each.get()); });
    auto result = std::move(*found);
    _jobs.erase(found);
    return result;
}

Jobs::Job& Jobs::insert(std::unique_ptr<Job> job)
{
    if (job->number == 0)
        job->number = _jobs.empty() ? 1 : _jobs.back()->number + 1;
    job->lastUse = ++_lastUse;
    auto const position =
        std::ranges::upper_bound(_jobs, job->number, {}, [](auto const& each) { return each->number; });
    return **_jobs.insert(position, std::move(job));
}

} // namespace endo::commands
