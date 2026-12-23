// SPDX-License-Identifier: Apache-2.0
#include <core/Utf8Path.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <expected>
#include <format>
#include <iterator>
#include <memory>
#include <mutex>
#include <new>
#include <ranges>
#include <span>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>

#include <commands/Patterns.hpp>
#include <commands/Pipeline.hpp>
#include <commands/Reader.hpp>
#include <commands/SystemText.hpp>
#include <commands/Table.hpp>
#include <platform/EnvironmentBlock.hpp>
#include <platform/Pipe.hpp>
#include <platform/PosixCompat.hpp>
#include <platform/Streams.hpp>

namespace endo::commands
{

namespace
{
    using core::platform::NativeHandle;
    using core::platform::PlatformError;

    constexpr auto NotStarted = int64_t { 126 };
    constexpr auto NotFound = int64_t { 127 };

    /// Added to the number of a signal that ended a program.
    constexpr auto SignalBase = 128;

    /// These have the same numbers on every system that has them.
    constexpr auto InterruptSignal = 2;
    constexpr auto KillSignal = 9;
    constexpr auto PipeSignal = 13;
    constexpr auto TerminateSignal = 15;

    /// How long programs may take to end after they were asked to.
    constexpr auto Patience = std::chrono::seconds { 1 };

    /// How often a pipeline asks for Ctrl-C.
    constexpr auto InterruptInterval = std::chrono::milliseconds { 50 };

    /// How much later than a program endo can learn of Ctrl-C.
    constexpr auto InterruptDelay = std::chrono::milliseconds { 100 };

    /// What Windows ends a program with that does not handle Ctrl-C (STATUS_CONTROL_C_EXIT).
    constexpr auto WindowsInterrupted = std::bit_cast<int>(0xC000'013AU);

    // --- Handles ---

    /// One end of a pipe, a file, or a standard stream of endo, which stays open.
    class Stream
    {
      public:
        /// Whether to close the handle.
        enum class Ownership : uint8_t
        {
            Borrowed,
            Owned,
        };

        Stream(NativeHandle handle, Ownership ownership) noexcept:
            _handle { handle }, _ownership { ownership }
        {
        }

        ~Stream()
        {
            if (_ownership == Ownership::Owned)
                core::platform::platformClose(_handle);
        }

        Stream(Stream const&) = delete;
        Stream(Stream&&) = delete;
        Stream& operator=(Stream const&) = delete;
        Stream& operator=(Stream&&) = delete;

        [[nodiscard]] NativeHandle handle() const noexcept { return _handle; }

      private:
        NativeHandle _handle;
        Ownership _ownership;
    };

    /// Closed once the last one that uses it is gone: after `2>&1`, two do.
    using SharedStream = std::shared_ptr<Stream const>;

    SharedStream borrow(NativeHandle handle)
    {
        return std::make_shared<Stream const>(handle, Stream::Ownership::Borrowed);
    }

    SharedStream own(NativeHandle handle)
    {
        return std::make_shared<Stream const>(handle, Stream::Ownership::Owned);
    }

    /// The streams of one stage. Whoever waits at the other end of a pipe waits until these are gone.
    struct Streams
    {
        SharedStream input;
        SharedStream output;
        SharedStream errors;
    };

    /// Both ends of a new pipe.
    struct PipeEnds
    {
        SharedStream reader;
        SharedStream writer;
    };

    std::expected<PipeEnds, CommandError> connect()
    {
        auto const pipe = platform::createPipe();
        if (!pipe)
            return std::unexpected(CommandError {
                .code = NotStarted,
                .message =
                    std::format("cannot connect the commands: {}", core::platform::toString(pipe.error())) });
        return PipeEnds { .reader = own((*pipe)->releaseReader()), .writer = own((*pipe)->releaseWriter()) };
    }

    // --- What is known before anything starts ---

    /// A stage that is ready to start.
    struct PreparedStage
    {
        std::string name;                            ///< As it was written.
        std::vector<std::string> arguments;          ///< Without the name; patterns are expanded.
        CommandDescription const* command = nullptr; ///< Null for a program.
        std::filesystem::path program;               ///< The file of a program.
        Streams streams;                             ///< Where it reads and writes.
        bool isInputConnected = false;               ///< Whether it reads what the stage before it writes.

        /// Whether its output goes to the next stage, or for the last one to the standard output of endo.
        /// Nobody has to read all of that, so it is no failure if it is closed.
        bool isOutputConnected = false;
        bool areErrorsConnected = false;  ///< The same for its errors, as after `2>&1`.
        bool areErrorsRedirected = false; ///< Whether its errors do not go to the standard error of endo.

        /// Whether the next stage reads its output or errors.
        bool writesToPipe = false;
    };

    /// Each of these ends the pipeline before it has begun.
    using Refusal = std::variant<CommandError, Stopped, Abandoned>;

    /// Turns arguments into texts.
    std::expected<std::vector<std::string>, Refusal> expandArguments(std::span<Argument const> arguments,
                                                                     Services& services)
    {
        auto result = std::vector<std::string> {};
        for (auto const& argument: arguments)
        {
            if (argument.kind == ArgumentKind::Text)
            {
                result.push_back(argument.text);
                continue;
            }
            auto const directory = currentDirectory(services.workingDirectory);
            if (!directory)
                return std::unexpected(CommandError { .code = 1, .message = directory.error() });
            auto press = Interrupt::None;
            auto files = expand(argument.text, services.files, *directory, services.patternStyle, [&] {
                press = services.takeInterrupt();
                return press != Interrupt::None;
            });
            if (press == Interrupt::Abandon)
                return std::unexpected(Abandoned {});
            if (!files)
                return std::unexpected(
                    std::visit([](auto& reason) { return Refusal { std::move(reason) }; }, files.error()));
            std::ranges::move(*files, std::back_inserter(result));
        }
        return result;
    }

    bool hasZero(std::string_view text)
    {
        return text.contains('\0');
    }

    /// Looks for the code point 0 in everything that the system gets: it ends a text there, so that another
    /// file could be opened and emptied.
    /// @return The error of the first one, or nothing.
    std::optional<CommandError> findZero(Pipeline const& pipeline, std::span<PreparedStage const> stages)
    {
        auto const refuse = [](std::string message) {
            return CommandError { .code = NotStarted, .message = std::move(message) };
        };
        for (auto const& [name, value]: pipeline.variables)
            if (hasZero(value))
                return refuse(std::format("cannot set '{}': its value contains the code point 0", name));
        for (auto const index: std::views::iota(std::size_t { 0 }, stages.size()))
        {
            auto const& stage = pipeline.stages[index];
            if (hasZero(stage.name))
                return refuse("cannot start a program whose name contains the code point 0");
            if (std::ranges::any_of(stages[index].arguments, hasZero))
                return refuse(
                    std::format("cannot start '{}': an argument contains the code point 0", stage.name));
            if (std::ranges::any_of(stage.redirects, hasZero, &Redirect::target))
                return refuse("cannot open a file whose name contains the code point 0");
        }
        return std::nullopt;
    }

    /// Finds what runs a stage, and completes its arguments.
    std::expected<void, CommandError> findRunner(Stage const& stage,
                                                 PreparedStage& prepared,
                                                 core::Environment const& environment,
                                                 Services const& services)
    {
        auto const notFound = [&] {
            return std::unexpected(
                CommandError { .code = NotFound, .message = std::format("'{}' was not found", stage.name) });
        };
        if (stage.kind == StageKind::Builtin)
        {
            prepared.command = findCommand(stage.name);
            if (prepared.command == nullptr || prepared.command->run == nullptr)
                return notFound();
            return {};
        }

        auto rules = services.programRules;
        rules.scripts = platform::ScriptRule::RunByEndo;
        auto found = platform::locatePrograms(
            stage.name, environment, services.files, rules, platform::SearchExtent::First);
        if (found.empty())
        {
            auto const path = toSystemPath(stage.name);
            if (!path || !platform::isProgramPath(stage.name, rules) || !services.files.exists(*path))
                return notFound();
            return std::unexpected(CommandError {
                .code = NotStarted,
                .message = std::format("cannot start '{}': it is not a program", stage.name) });
        }
        prepared.program = std::move(found.front());
        if (auto const text = core::pathToUtf8(prepared.program); platform::isEndoScript(text))
        {
            prepared.arguments.insert(prepared.arguments.begin(), text);
            prepared.program = services.endoProgram;
        }
        return {};
    }

    /// The error if the system has no more threads.
    CommandError noThread(std::system_error const& error)
    {
        return CommandError { .code = NotStarted,
                              .message = toValidUtf8(
                                  std::format("cannot start the commands: {}", error.code().message())) };
    }

    /// Opens the file of a redirect.
    std::expected<SharedStream, CommandError> openTarget(Redirect const& redirect,
                                                         platform::ProcessManager& processes)
    {
        auto const flags = [&] {
            switch (redirect.kind)
            {
                case RedirectKind::Input: return O_RDONLY;
                case RedirectKind::AppendOutput:
                case RedirectKind::AppendErrors: return O_WRONLY | O_CREAT | O_APPEND;
                default: return O_WRONLY | O_CREAT | O_TRUNC;
            }
        }();
        auto const refuse = [&](std::string_view reason) {
            return std::unexpected(
                CommandError { .code = NotStarted,
                               .message = std::format("cannot open '{}': {}", redirect.target, reason) });
        };
        auto const path = toSystemPath(redirect.target);
        if (!path)
            return refuse("the system cannot express this name");
        auto const file = processes.openFile(*path, flags);
        if (!file)
            return refuse(core::platform::toString(file.error()));
        return own(*file);
    }

    /// The files of all redirects by their stages, in the order of the redirects. Null for ErrorsToOutput.
    using Targets = std::vector<std::vector<SharedStream>>;

    /// Opens the files of all redirects, in their order.
    /// @param redirects Those of each stage.
    /// @param processes Opens the files.
    /// @param isAbandoned Whether nobody wants them any more. Then no further file is opened, and so emptied.
    std::expected<Targets, CommandError> openTargets(std::span<std::vector<Redirect> const> redirects,
                                                     platform::ProcessManager& processes,
                                                     std::atomic<bool> const& isAbandoned)
    {
        auto result = Targets {};
        for (auto const& ofStage: redirects)
        {
            auto& targets = result.emplace_back();
            for (auto const& redirect: ofStage)
            {
                if (isAbandoned)
                    return Targets {};
                if (redirect.kind == RedirectKind::ErrorsToOutput)
                {
                    targets.emplace_back();
                    continue;
                }
                auto file = openTarget(redirect, processes);
                if (!file)
                    return std::unexpected(std::move(file.error()));
                targets.push_back(*std::move(file));
            }
        }
        return result;
    }

    /// What a thread that opens files leaves behind.
    struct Opening
    {
        std::mutex mutex;                                           ///< Guards the result.
        std::condition_variable hasEnded;                           ///< The result is there.
        std::atomic<bool> isAbandoned = false;                      ///< Nobody waits for it any more.
        std::optional<std::expected<Targets, CommandError>> result; ///< The files, or why there are none.
    };

    /// Does openTargets() in a thread of its own, since opening a named pipe waits for somebody at its other
    /// end. If Ctrl-C ends that wait, the thread stays behind, and closes what it still opens.
    std::expected<Targets, Refusal> openTargetsUnlessStopped(Pipeline const& pipeline, Services& services)
    {
        auto redirects = std::vector<std::vector<Redirect>> {};
        for (auto const& stage: pipeline.stages)
            redirects.push_back(stage.redirects);
        if (std::ranges::all_of(redirects, [](auto const& ofStage) { return ofStage.empty(); }))
            return Targets(redirects.size());

        auto const opening = std::make_shared<Opening>();
        auto thread = std::thread {};
        try
        {
            thread =
                services.startThread([opening, own = std::move(redirects), processes = &services.processes] {
                    auto targets = openTargets(own, *processes, opening->isAbandoned);
                    {
                        auto const lock = std::scoped_lock { opening->mutex };
                        opening->result = std::move(targets);
                    }
                    opening->hasEnded.notify_all();
                });
        }
        catch (std::system_error const& error)
        {
            return std::unexpected(noThread(error));
        }

        auto const refusalOf = [](Interrupt press) {
            return press == Interrupt::Abandon ? Refusal { Abandoned {} } : Refusal { Stopped {} };
        };
        auto lock = std::unique_lock { opening->mutex };
        while (
            !opening->hasEnded.wait_for(lock, InterruptInterval, [&] { return opening->result.has_value(); }))
        {
            lock.unlock();
            auto const press = services.takeInterrupt();
            lock.lock();
            if (press == Interrupt::None)
                continue;
            opening->isAbandoned = true;
            thread.detach();
            return std::unexpected(refusalOf(press));
        }
        lock.unlock();
        thread.join();
        auto& result = *opening->result;
        if (result)
            return *std::move(result);
        // Ctrl-C can also make the system give up the wait.
        if (auto const press = services.takeInterrupt(); press != Interrupt::None)
            return std::unexpected(refusalOf(press));
        return std::unexpected(std::move(result.error()));
    }

    /// Applies the redirects of a stage, in their order.
    void applyRedirects(std::span<Redirect const> redirects,
                        std::span<SharedStream> targets,
                        Streams& streams)
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, redirects.size()))
        {
            auto& target = targets[index];
            switch (redirects[index].kind)
            {
                case RedirectKind::Input: streams.input = std::move(target); break;
                case RedirectKind::Output:
                case RedirectKind::AppendOutput: streams.output = std::move(target); break;
                case RedirectKind::Errors:
                case RedirectKind::AppendErrors: streams.errors = std::move(target); break;
                case RedirectKind::ErrorsToOutput: streams.errors = streams.output; break;
            }
        }
    }

    /// Everything that is ready to start.
    struct Plan
    {
        std::vector<PreparedStage> stages;
        SharedStream inputWriter;    ///< Where the input goes; null if there is none.
        SharedStream capturedOutput; ///< Where the output comes from; null if it is not captured.
    };

    /// Creates the pipes between the stages.
    std::expected<void, CommandError> connectStages(Pipeline const& pipeline,
                                                    Services const& services,
                                                    Plan& plan)
    {
        auto next = borrow(services.standard.input);
        if (pipeline.input)
        {
            auto ends = connect();
            if (!ends)
                return std::unexpected(std::move(ends.error()));
            next = std::move(ends->reader);
            plan.inputWriter = std::move(ends->writer);
        }
        for (auto& stage: plan.stages)
        {
            stage.streams.input = std::move(next);
            stage.streams.errors = borrow(services.standard.errors);
            auto const isLast = &stage == &plan.stages.back();
            if (isLast && pipeline.mode == OutputMode::Print)
            {
                stage.streams.output = borrow(services.standard.output);
                break;
            }
            auto ends = connect();
            if (!ends)
                return std::unexpected(std::move(ends.error()));
            stage.streams.output = std::move(ends->writer);
            (isLast ? plan.capturedOutput : next) = std::move(ends->reader);
        }
        return {};
    }

    /// Does everything that can fail before the first stage starts.
    std::expected<Plan, Refusal> prepare(Pipeline const& pipeline, Services& services)
    {
        auto plan = Plan {};
        for (auto const& stage: pipeline.stages)
        {
            auto arguments = expandArguments(stage.arguments, services);
            if (!arguments)
                return std::unexpected(std::move(arguments.error()));
            plan.stages.push_back(PreparedStage { .name = stage.name, .arguments = *std::move(arguments) });
        }

        if (auto zero = findZero(pipeline, plan.stages))
            return std::unexpected(*std::move(zero));

        auto const environment = platform::OverlayEnvironment { services.environment, pipeline.variables };
        auto refusal = std::optional<CommandError> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, plan.stages.size()))
            if (auto found = findRunner(pipeline.stages[index], plan.stages[index], environment, services);
                !found)
                refusal = std::move(found.error());
        if (refusal)
            return std::unexpected(*std::move(refusal));

        if (auto connected = connectStages(pipeline, services, plan); !connected)
            return std::unexpected(std::move(connected.error()));
        auto targets = openTargetsUnlessStopped(pipeline, services);
        if (!targets)
            return std::unexpected(std::move(targets.error()));
        for (auto const index: std::views::iota(std::size_t { 0 }, plan.stages.size()))
        {
            auto& stage = plan.stages[index];
            auto const [input, output, errors] = stage.streams;
            applyRedirects(pipeline.stages[index].redirects, (*targets)[index], stage.streams);
            auto const isLast = index + 1 == plan.stages.size();
            auto const isRead = !isLast || pipeline.mode == OutputMode::Print;
            stage.isInputConnected = index > 0 && stage.streams.input == input;
            stage.isOutputConnected = isRead && stage.streams.output == output;
            stage.areErrorsConnected = isRead && stage.streams.errors == output;
            stage.areErrorsRedirected = stage.streams.errors != errors;
            stage.writesToPipe = !isLast && (stage.isOutputConnected || stage.areErrorsConnected);
        }
        return plan;
    }

    // --- Running ---

    /// How a stage ended.
    struct Ending
    {
        CommandError error;          ///< Only if it failed.
        bool hasFailed = false;      ///< Whether the pipeline fails with it.
        bool needsReader = false;    ///< Whether it has not failed if the next stage ended before it.
        bool wasInterrupted = false; ///< Whether Ctrl-C ended it.
        bool hasReadInput = false;   ///< Whether it is known to have read its input to the end.
        bool lacksReader = false;    ///< Whether nobody reads the standard output of endo it wrote to.
        std::uint64_t exitTime = 0;  ///< Of a program, see platform::WaitResult.
        std::size_t endedBefore = 0; ///< How many stages were known to have ended before it.
    };

    Ending failed(int64_t code, std::string message)
    {
        return Ending { .error = { .code = code, .message = std::move(message) }, .hasFailed = true };
    }

    Ending notStarted(std::string_view name, std::string_view reason)
    {
        return failed(NotStarted, std::format("cannot start '{}': {}", name, reason));
    }

    Ending failedWithCode(std::string_view name, int exitCode)
    {
        auto const code = toErrorCode(exitCode);
        return failed(code, std::format("'{}' failed with exit code {}", name, code));
    }

    /// What all threads of a pipeline share. Those that wait for programs can live longer than the pipeline,
    /// and use nothing else.
    struct State
    {
        std::mutex mutex;                           ///< Guards what follows, up to the flags.
        std::condition_variable hasChanged;         ///< Something has ended.
        std::vector<std::optional<Ending>> endings; ///< Of the stages that have ended.
        std::vector<std::optional<core::platform::ProcessId>> programs; ///< Those that run, by their stages.
        std::size_t runningStreams = 0; ///< Threads for the input and the captured output.
        std::size_t changes = 0;        ///< Counts what has ended.
        std::string captured;           ///< The output read so far.
        bool isCaptureComplete = true;  ///< Whether nothing more will be read.
        bool hasCaptureFailed = false;  ///< Whether the system could not read all of it.
        bool isTooLarge = false;        ///< Whether it was more than allowed.

        std::atomic<bool> stopCommands = false; ///< Asks the built-in commands to end.
        std::atomic<std::size_t> presses = 0; ///< How often Ctrl-C was pressed, for commands that pass it on.
        std::atomic<bool> stopStreams = false; ///< Asks those who feed the input and read the output to end.

        platform::ProcessManager* processes = nullptr;          ///< Never null. Outlives all threads.
        ClosedPipeRule closedPipeRule = ClosedPipeRule::Signal; ///< When a stage has not failed.

        /// Whether all stages have ended. The mutex has to be held.
        [[nodiscard]] bool haveAllEnded() const
        {
            return std::ranges::all_of(endings, [](auto const& ending) { return ending.has_value(); });
        }

        /// Says how a stage has ended.
        void note(std::size_t index, Ending ending)
        {
            {
                auto const lock = std::scoped_lock { mutex };
                ending.endedBefore = static_cast<std::size_t>(
                    std::ranges::count_if(endings, [](auto const& other) { return other.has_value(); }));
                endings[index] = std::move(ending);
                ++changes;
            }
            hasChanged.notify_all();
        }
    };

    /// Whether a stage ended before the program that wrote into its input, for ClosedPipeRule::Order.
    bool endedBefore(Ending const& reader, Ending const& writer)
    {
        // Whoever has read everything ended because the other one did, even if that was noticed first.
        if (reader.hasReadInput)
            return false;
        if (reader.exitTime != 0 && writer.exitTime != 0 && reader.exitTime != writer.exitTime)
            return reader.exitTime < writer.exitTime;
        return reader.endedBefore < writer.endedBefore;
    }

    /// What the end of a program means.
    Ending endingOfProgram(PreparedStage const& stage,
                           platform::WaitResult const& result,
                           ClosedPipeRule rule)
    {
        if (!result.signaled && result.exitCode == 0)
            return {};
        auto const byPipe =
            result.signaled ? result.signal == PipeSignal : result.exitCode == SignalBase + PipeSignal;
        if (stage.writesToPipe && rule == ClosedPipeRule::Signal && byPipe)
            return {};
        auto ending = result.signaled
                          ? failed(SignalBase + result.signal,
                                   std::format("'{}' was ended by signal {}", stage.name, result.signal))
                          : failedWithCode(stage.name, result.exitCode);
        ending.needsReader = stage.writesToPipe && rule == ClosedPipeRule::Order;
        return ending;
    }

    /// Whether Ctrl-C ended a program, and not the program itself.
    bool wasInterrupted(platform::WaitResult const& result)
    {
        if (result.signaled)
            return result.signal == InterruptSignal;
        return result.exitCode == StoppedExitCode || result.exitCode == WindowsInterrupted;
    }

    /// Runs a program and waits for its end.
    Ending runProgram(State& state,
                      std::size_t index,
                      PreparedStage& stage,
                      platform::EnvironmentOverlay const& variables)
    {
        auto config = platform::SpawnConfig {};
        config.program = std::move(stage.program);
        config.arguments = std::move(stage.arguments);
        config.stdinFd = stage.streams.input->handle();
        config.stdoutFd = stage.streams.output->handle();
        config.stderrFd = stage.streams.errors->handle();
        config.environmentOverlay = variables;
        auto const process = state.processes->spawn(config);
        // The program has its own copies, or needs none. With these open, the stages around it would not
        // learn that it has ended.
        stage.streams = {};
        if (!process)
            return notStarted(stage.name,
                              process.error() == PlatformError::InvalidArgument
                                  ? "an argument for a batch file contains a line break"
                                  : core::platform::toString(process.error()));

        {
            auto const lock = std::scoped_lock { state.mutex };
            state.programs[index] = *process;
        }
        auto const result = state.processes->wait(*process);
        {
            auto const lock = std::scoped_lock { state.mutex };
            state.programs[index].reset();
        }
        if (!result)
            return failed(1, std::format("it is unknown how '{}' ended", stage.name));
        auto ending = endingOfProgram(stage, *result, state.closedPipeRule);
        ending.wasInterrupted = wasInterrupted(*result);
        ending.exitTime = result->exitTime;
        return ending;
    }

    /// What a write of a built-in command means for the pipeline.
    enum class WriteOutcome : std::uint8_t
    {
        Fine,      ///< Everything is written, or nobody has to know that it is not.
        NotNeeded, ///< Whoever read it wants no more.
        Lost,      ///< It cannot be written.
    };

    WriteOutcome outcomeOf(platform::WriteResult result, bool isConnected)
    {
        if (result == platform::WriteResult::Complete)
            return WriteOutcome::Fine;
        return result == platform::WriteResult::Closed && isConnected ? WriteOutcome::NotNeeded
                                                                      : WriteOutcome::Lost;
    }

    /// What the end of a built-in command means.
    Ending endingOfCommand(PreparedStage const& stage, Context const& context, int exitCode)
    {
        auto const output = outcomeOf(context.written, stage.isOutputConnected);
        // There is nowhere left to tell that the standard error of endo is gone.
        auto const errors = stage.areErrorsRedirected
                                ? outcomeOf(context.writtenErrors, stage.areErrorsConnected)
                                : WriteOutcome::Fine;
        if (output == WriteOutcome::Lost || errors == WriteOutcome::Lost)
            return failed(exitCode != 0 ? toErrorCode(exitCode) : 1,
                          std::format("'{}' could not write its output", stage.name));
        if (exitCode == 0 || output == WriteOutcome::NotNeeded || errors == WriteOutcome::NotNeeded)
            return {};
        return failedWithCode(stage.name, exitCode);
    }

    /// One pipeline while it runs.
    class Run
    {
      public:
        Run(Pipeline const& pipeline, Services& services, Plan plan);

        /// Starts everything and waits for its end.
        [[nodiscard]] PipelineResult execute();

      private:
        using Lock = std::unique_lock<std::mutex>;

        /// Starts everything, or nothing if the input or the output cannot be handled.
        [[nodiscard]] std::expected<void, CommandError> start();

        /// @throws std::system_error if the system has no more threads.
        void startStream(void (Run::*run)(SharedStream const&), SharedStream stream);
        void startStage(std::size_t index);

        void feedInput(SharedStream const& writer);
        void readOutput(SharedStream const& reader);

        [[nodiscard]] Ending runCommand(PreparedStage const& stage);

        /// Waits until the output is read as well.
        /// @return How the pipeline ended, if Ctrl-C decided that.
        [[nodiscard]] std::optional<PipelineResult> wait(Lock& lock);

        /// Decides what Ctrl-C means once all stages have ended.
        /// @param press What is known so far.
        [[nodiscard]] Interrupt settle(Lock& lock, Interrupt press);

        /// Asks for Ctrl-C, without holding the lock.
        [[nodiscard]] Interrupt takeInterrupt(Lock& lock);

        void endStages(Lock& lock);

        /// Ends the built-in commands and what feeds and reads them, but not the programs.
        void endThreads(Lock& lock);
        [[nodiscard]] PipelineResult result();

        Pipeline const* _pipeline;
        Services* _services;
        Plan _plan;
        std::shared_ptr<State> _state = std::make_shared<State>();
        std::function<bool()> const _isStopping = [this] {
            return _state->stopCommands.load();
        };
        std::function<bool()> const _areStreamsStopping = [this] {
            return _state->stopStreams.load();
        };
        std::mutex _terminalMutex;                ///< Held while the terminal is asked.
        std::vector<std::thread> _programThreads; ///< Those that wait for programs.
        std::vector<std::thread> _commandThreads; ///< Those of built-in commands.
        std::vector<std::thread> _streamThreads;  ///< Those that feed the input and read the output.
        std::vector<std::size_t> _commands;       ///< The stages that are built-in commands.
        bool _hasPrograms = false; ///< Whether there is a program, also one that a command runs.
    };

    Run::Run(Pipeline const& pipeline, Services& services, Plan plan):
        _pipeline { &pipeline }, _services { &services }, _plan { std::move(plan) }
    {
        _state->endings.resize(_plan.stages.size());
        _state->programs.resize(_plan.stages.size());
        _state->isCaptureComplete = _plan.capturedOutput == nullptr;
        _state->processes = &services.processes;
        _state->closedPipeRule = services.closedPipeRule;
    }

    PipelineResult Run::execute()
    {
        auto const started = start();
        auto stopped = std::optional<PipelineResult> {};
        {
            auto lock = Lock { _state->mutex };
            if (started)
                stopped = wait(lock);
            if (_state->isTooLarge)
                endStages(lock);
            endThreads(lock);
        }
        for (auto* const threads: { &_commandThreads, &_streamThreads })
            for (auto& thread: *threads)
                thread.join();
        for (auto& thread: _programThreads)
        {
            // Nobody waits any more for programs that go on running.
            if (stopped && std::holds_alternative<Abandoned>(*stopped))
                thread.detach();
            else
                thread.join();
        }
        if (!started)
            return started.error();
        if (_services->readerIsGone && std::ranges::any_of(_state->endings, [](auto const& ending) {
                return ending && ending->lacksReader;
            }))
            _services->readerIsGone();
        return stopped ? *std::move(stopped) : result();
    }

    std::expected<void, CommandError> Run::start()
    {
        // These come first, since no stage may start if nobody handles its input or output.
        try
        {
            if (_plan.inputWriter)
                startStream(&Run::feedInput, std::exchange(_plan.inputWriter, nullptr));
            if (_plan.capturedOutput)
                startStream(&Run::readOutput, std::exchange(_plan.capturedOutput, nullptr));
        }
        catch (std::system_error const& error)
        {
            _plan = {};
            return std::unexpected(noThread(error));
        }
        for (auto const index: std::views::iota(std::size_t { 0 }, _plan.stages.size()))
            startStage(index);
        return {};
    }

    void Run::startStream(void (Run::*run)(SharedStream const&), SharedStream stream)
    {
        auto const lock = std::scoped_lock { _state->mutex };
        _streamThreads.push_back(_services->startThread([this, run, own = std::move(stream)]() mutable {
            (this->*run)(own);
            own.reset();
            {
                auto const endLock = std::scoped_lock { _state->mutex };
                --_state->runningStreams;
                ++_state->changes;
            }
            _state->hasChanged.notify_all();
        }));
        ++_state->runningStreams;
    }

    void Run::startStage(std::size_t index)
    {
        auto stage = std::exchange(_plan.stages[index], {});
        auto const name = stage.name;
        _hasPrograms = _hasPrograms || stage.command == nullptr || stage.command->spawnsChild;
        try
        {
            if (stage.command == nullptr)
            {
                _programThreads.push_back(
                    _services->startThread([state = _state,
                                            index,
                                            own = std::move(stage),
                                            variables = _pipeline->variables]() mutable {
                        state->note(index, runProgram(*state, index, own, variables));
                    }));
            }
            else
            {
                _commandThreads.push_back(_services->startThread([this, index, own = std::move(stage)] {
                    // Before the streams are closed: the stage in front of it then ends after it.
                    _state->note(index, runCommand(own));
                }));
                _commands.push_back(index);
            }
        }
        catch (std::system_error const& error)
        {
            _state->note(index, notStarted(name, toValidUtf8(error.code().message())));
        }
    }

    void Run::feedInput(SharedStream const& writer)
    {
        // If nobody reads it, the rest is dropped.
        std::ignore = platform::writeAll(writer->handle(), *_pipeline->input, _areStreamsStopping);
    }

    void Run::readOutput(SharedStream const& reader)
    {
        auto isTooLarge = false;
        try
        {
            auto lines = LineReader { reader->handle(), _areStreamsStopping };
            auto output = lines.all(_services->captureLimit);
            isTooLarge = output && output->size() > _services->captureLimit;
            auto const lock = std::scoped_lock { _state->mutex };
            _state->hasCaptureFailed = !output;
            if (output && !isTooLarge)
                _state->captured = *std::move(output);
        }
        catch (std::bad_alloc const&)
        {
            isTooLarge = true;
        }
        auto const lock = std::scoped_lock { _state->mutex };
        _state->isCaptureComplete = true;
        _state->isTooLarge = _state->isTooLarge || isTooLarge;
    }

    Ending Run::runCommand(PreparedStage const& stage)
    {
        // The commands expect their name first.
        auto arguments = stage.arguments;
        arguments.emplace(arguments.begin(), stage.name);
        // A command that runs a program passes each press on to it. It tells two of them apart by a no in
        // between.
        auto const runsProgram = stage.command->spawnsChild;
        auto const isPressedAgain =
            std::function<bool()> { [this, seen = std::size_t { 0 }, wasPressed = false]() mutable {
                wasPressed = !wasPressed && _state->presses > seen;
                if (wasPressed)
                    ++seen;
                return wasPressed;
            } };
        auto terminal = _services->terminal;
        terminal.inputIsTerminal =
            terminal.inputIsTerminal && stage.streams.input->handle() == _services->standard.input;
        if (terminal.sixel)
            terminal.sixel = [this, sixel = std::move(terminal.sixel)] {
                auto const lock = std::scoped_lock { _terminalMutex };
                return sixel();
            };
        try
        {
            auto clipboard = _services->makeClipboard();
            auto context = Context { .files = _services->files,
                                     .workingDirectory = _services->workingDirectory,
                                     .environment = _services->environment,
                                     .variables = _pipeline->variables,
                                     .processes = _services->processes,
                                     .processList = _services->processList,
                                     .system = _services->system,
                                     .highlighters = _services->highlighters,
                                     .clipboard = clipboard,
                                     .input = stage.streams.input->handle(),
                                     .output = stage.streams.output->handle(),
                                     .errors = stage.streams.errors->handle(),
                                     .terminal = std::move(terminal),
                                     .stop = runsProgram ? isPressedAgain : _isStopping,
                                     .variablesToChange = &_services->environment };
            auto const exitCode = commands::runCommand(*stage.command, context, arguments);

            // A command that was told to stop can end with any error, since its reading or writing was cut
            // short.
            if (!runsProgram && _isStopping()
                && (exitCode != 0 || context.written != platform::WriteResult::Complete
                    || context.writtenErrors != platform::WriteResult::Complete))
            {
                auto ending = failedWithCode(stage.name, StoppedExitCode);
                ending.wasInterrupted = true;
                return ending;
            }
            auto ending = endingOfCommand(stage, context, exitCode);
            ending.wasInterrupted = wasInterrupted(platform::WaitResult { .exitCode = exitCode });
            ending.lacksReader =
                _pipeline->mode == OutputMode::Print && !stage.writesToPipe
                && outcomeOf(context.written, stage.isOutputConnected) == WriteOutcome::NotNeeded;
            ending.hasReadInput = stage.isInputConnected && context.reader && context.reader->hasEnded();
            return ending;
        }
        catch (std::exception const& error)
        {
            return failed(1, toValidUtf8(std::format("'{}' failed: {}", stage.name, error.what())));
        }
    }

    std::optional<PipelineResult> Run::wait(Lock& lock)
    {
        auto press = Interrupt::None;
        auto haveEnded = false;
        while (!_state->isTooLarge)
        {
            auto const changes = _state->changes;
            if (!haveEnded && _state->haveAllEnded())
            {
                haveEnded = true;
                press = settle(lock, press);
            }
            else if (auto const next = takeInterrupt(lock); next != Interrupt::None)
            {
                press = next;
            }

            if (press == Interrupt::Abandon)
                return Abandoned {};
            // Only a process that a stage left behind still holds the output, and it need not end by Ctrl-C.
            if (haveEnded && press == Interrupt::Noted)
                return Stopped {};
            if (haveEnded && _state->isCaptureComplete)
                break;

            if (press == Interrupt::Noted)
            {
                _state->stopCommands = true;
                for (auto& thread: _commandThreads)
                    wakeThread(thread);
            }
            // While Ctrl-C was asked for, something can have ended.
            _state->hasChanged.wait_for(lock, InterruptInterval, [&] { return _state->changes != changes; });
        }
        return std::nullopt;
    }

    Interrupt Run::settle(Lock& lock, Interrupt press)
    {
        // A press right before the end is not known yet.
        if (press == Interrupt::None)
            press = takeInterrupt(lock);
        auto const wasInterrupted = std::ranges::any_of(
            _state->endings, [](std::optional<Ending> const& ending) { return ending->wasInterrupted; });
        // The program can learn of it before endo does.
        auto const deadline = std::chrono::steady_clock::now() + InterruptDelay;
        while (wasInterrupted && press == Interrupt::None && std::chrono::steady_clock::now() < deadline)
        {
            _state->hasChanged.wait_for(lock, std::chrono::milliseconds { 5 });
            press = takeInterrupt(lock);
        }
        // Programs that went on have dealt with it themselves. Built-in commands never do: one that was
        // faster than Ctrl-C has not handled it.
        return press == Interrupt::Noted && !wasInterrupted && _hasPrograms ? Interrupt::None : press;
    }

    Interrupt Run::takeInterrupt(Lock& lock)
    {
        lock.unlock();
        auto const result = _services->takeInterrupt();
        lock.lock();
        if (result != Interrupt::None)
            ++_state->presses;
        return result;
    }

    void Run::endStages(Lock& lock)
    {
        _state->stopCommands = true;
        // A program can start while this runs, so it is told again and again.
        auto const deadline = std::chrono::steady_clock::now() + Patience;
        while (!_state->haveAllEnded())
        {
            auto const signal = std::chrono::steady_clock::now() < deadline ? TerminateSignal : KillSignal;
            for (auto const& program: _state->programs)
                // If it has just ended, there is nothing left to do.
                if (program)
                    std::ignore = _services->processes.sendSignal(*program, signal);
            for (auto& thread: _commandThreads)
                wakeThread(thread);
            ++_state->presses;
            _state->hasChanged.wait_for(lock, InterruptInterval);
        }
    }

    void Run::endThreads(Lock& lock)
    {
        auto const isRunning = [this] {
            return _state->runningStreams != 0 || std::ranges::any_of(_commands, [this](std::size_t index) {
                       return !_state->endings[index];
                   });
        };
        _state->stopCommands = true;
        // Processes that a stage left behind can still hold the other ends of the pipes.
        _state->stopStreams = true;
        while (isRunning())
        {
            for (auto* const threads: { &_commandThreads, &_streamThreads })
                for (auto& thread: *threads)
                    wakeThread(thread);
            // Commands that run a program end only with that.
            ++_state->presses;
            _state->hasChanged.wait_for(lock, InterruptInterval);
        }
    }

    PipelineResult Run::result()
    {
        if (_state->isTooLarge)
            return TooLarge {};
        auto const* next = static_cast<Ending const*>(nullptr);
        for (auto& ending: _state->endings | std::views::reverse)
        {
            if (ending->hasFailed && !(ending->needsReader && endedBefore(*next, *ending)))
                return std::move(ending->error);
            next = &*ending;
        }

        if (_state->hasCaptureFailed)
            return CommandError { .code = 1, .message = "cannot read the output" };
        auto& output = _state->captured;
        if (auto const size = validUtf8Size(output); size != output.size())
            return CommandError { .code = 1,
                                  .message =
                                      std::format("the output is not UTF-8, as byte {} shows", size + 1) };
        for (auto const lineBreak: { std::string_view { "\r\n" }, std::string_view { "\n" } })
        {
            if (!output.ends_with(lineBreak))
                continue;
            output.resize(output.size() - lineBreak.size());
            break;
        }
        return std::move(output);
    }
} // namespace

PipelineResult run(Pipeline const& pipeline, Services& services)
{
    auto plan = prepare(pipeline, services);
    if (!plan)
        return std::visit(
            [](auto& refusal) -> PipelineResult {
                if constexpr (std::is_same_v<std::remove_reference_t<decltype(refusal)>, CommandError>)
                    refusal.message = toValidUtf8(std::move(refusal.message));
                return std::move(refusal);
            },
            plan.error());
    return Run { pipeline, services, *std::move(plan) }.execute();
}

} // namespace endo::commands
