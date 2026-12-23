// SPDX-License-Identifier: Apache-2.0
#include <core/Utf8Path.hpp>

#include <algorithm>
#include <atomic>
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
    constexpr auto KillSignal = 9;
    constexpr auto PipeSignal = 13;
    constexpr auto TerminateSignal = 15;

    /// How long programs may take to end after they were asked to.
    constexpr auto Patience = std::chrono::seconds { 1 };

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
        std::string_view name;                       ///< As it was written.
        std::vector<std::string> arguments;          ///< Without the name; patterns are expanded.
        CommandDescription const* command = nullptr; ///< Null for a program.
        std::filesystem::path program;               ///< The file of a program.
        Streams streams;                             ///< Where it reads and writes.
        bool writesToPipe = false;                   ///< Whether the next stage reads its output or errors.
    };

    /// Either of the two ends the pipeline before it has begun.
    using Refusal = std::variant<CommandError, Stopped>;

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
            auto files = expand(argument.text, services.files, *directory, services.patternStyle, [&] {
                return services.takeInterrupt() != Interrupt::None;
            });
            if (!files)
                return std::unexpected(std::move(files.error()));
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

    /// Applies the redirects of a stage, in their order.
    std::expected<void, CommandError> applyRedirects(std::span<Redirect const> redirects,
                                                     Streams& streams,
                                                     platform::ProcessManager& processes)
    {
        for (auto const& redirect: redirects)
        {
            if (redirect.kind == RedirectKind::ErrorsToOutput)
            {
                streams.errors = streams.output;
                continue;
            }
            auto file = openTarget(redirect, processes);
            if (!file)
                return std::unexpected(std::move(file.error()));
            switch (redirect.kind)
            {
                case RedirectKind::Input: streams.input = *std::move(file); break;
                case RedirectKind::Output:
                case RedirectKind::AppendOutput: streams.output = *std::move(file); break;
                default: streams.errors = *std::move(file); break;
            }
        }
        return {};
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
        for (auto const index: std::views::iota(std::size_t { 0 }, plan.stages.size()))
        {
            auto& stage = plan.stages[index];
            auto const pipe = stage.streams.output;
            if (auto applied =
                    applyRedirects(pipeline.stages[index].redirects, stage.streams, services.processes);
                !applied)
                return std::unexpected(std::move(applied.error()));
            stage.writesToPipe = index + 1 < plan.stages.size()
                                 && (stage.streams.output == pipe || stage.streams.errors == pipe);
        }
        return plan;
    }

    // --- Running ---

    /// How a stage ended.
    struct Ending
    {
        CommandError error;        ///< Only if it failed.
        bool hasFailed = false;    ///< Whether the pipeline fails with it.
        bool hasReadInput = false; ///< Whether it is known to have read its input to the end.
    };

    /// A program that runs.
    struct RunningProgram
    {
        core::platform::ProcessId process = core::platform::InvalidProcessId; ///< Its number.
        std::optional<platform::WaitResult> result; ///< How it ended, if not its own thread found out.
    };

    /// What all threads of a pipeline share.
    struct State
    {
        std::mutex mutex;                                    ///< Guards all but the flags.
        std::condition_variable hasChanged;                  ///< Something has ended.
        std::vector<std::optional<Ending>> endings;          ///< Of the stages that have ended.
        std::vector<std::optional<RunningProgram>> programs; ///< Those that run, by their stages.
        std::size_t endedCount = 0;                          ///< How many stages have ended.
        std::string captured;                                ///< The output read so far.
        bool isCaptureComplete = true;                       ///< Whether nothing more will be read.
        bool hasCaptureFailed = false;                       ///< Whether the system could not read all of it.
        bool isTooLarge = false;                             ///< Whether it was more than allowed.

        std::atomic<bool> stopCommands = false; ///< Asks the built-in commands to end.
        std::atomic<bool> stopStreams = false;  ///< Asks those who feed the input and read the output to end.
    };

    /// One pipeline while it runs.
    class Run
    {
      public:
        Run(Pipeline const& pipeline, Services& services, Plan plan);

        /// Starts everything and waits for its end.
        [[nodiscard]] PipelineResult execute();

      private:
        void start();
        void startThread(std::size_t index);
        void feedInput(SharedStream const& writer);
        void readOutput(SharedStream const& reader);

        /// Runs a stage and says how it ended. Its streams are closed after that has been noted.
        void runStage(std::size_t index, PreparedStage stage);
        [[nodiscard]] Ending runCommand(PreparedStage const& stage);
        [[nodiscard]] Ending runProgram(std::size_t index, PreparedStage& stage);
        [[nodiscard]] Ending endingOf(std::size_t index,
                                      PreparedStage const& stage,
                                      platform::WaitResult const& result);
        /// Whether the next stage has ended before this one, for ClosedPipeRule::Order.
        [[nodiscard]] bool hasNextStoppedReading(std::size_t index);
        void note(std::size_t index, Ending ending);

        void endStages(std::unique_lock<std::mutex>& lock);
        [[nodiscard]] PipelineResult result();

        Pipeline const* _pipeline;
        Services* _services;
        Plan _plan;
        State _state;
        std::function<bool()> const _isStopping = [this] {
            return _state.stopCommands.load();
        };
        std::function<bool()> const _areStreamsStopping = [this] {
            return _state.stopStreams.load();
        };
        std::mutex _terminalMutex; ///< Held while the terminal is asked.
        std::vector<std::thread> _stageThreads;
        std::vector<std::thread> _streamThreads;
    };

    Ending failed(int64_t code, std::string message)
    {
        return Ending { .error = { .code = code, .message = std::move(message) }, .hasFailed = true };
    }

    Ending notStarted(std::string_view name, std::string_view reason)
    {
        return failed(NotStarted, std::format("cannot start '{}': {}", name, reason));
    }

    /// What the exit code of a built-in command means.
    Ending endingOfCommand(std::string_view name, int exitCode, platform::WriteResult written)
    {
        if (written == platform::WriteResult::Closed)
            return {};
        if (written == platform::WriteResult::Failed)
            return failed(exitCode != 0 ? toErrorCode(exitCode) : 1,
                          std::format("'{}' could not write its output", name));
        if (exitCode == 0)
            return {};
        auto const code = toErrorCode(exitCode);
        return failed(code, std::format("'{}' failed with exit code {}", name, code));
    }

    Run::Run(Pipeline const& pipeline, Services& services, Plan plan):
        _pipeline { &pipeline }, _services { &services }, _plan { std::move(plan) }
    {
        _state.endings.resize(_plan.stages.size());
        _state.programs.resize(_plan.stages.size());
        _state.isCaptureComplete = _plan.capturedOutput == nullptr;
    }

    PipelineResult Run::execute()
    {
        start();
        {
            auto lock = std::unique_lock { _state.mutex };
            _state.hasChanged.wait(lock, [this] {
                return _state.isTooLarge
                       || (_state.endedCount == _state.endings.size() && _state.isCaptureComplete);
            });
            if (_state.isTooLarge)
                endStages(lock);
        }
        for (auto& thread: _stageThreads)
            thread.join();
        // Processes that a stage left behind can still hold the other ends of these.
        _state.stopStreams = true;
        for (auto& thread: _streamThreads)
            thread.join();
        return result();
    }

    void Run::start()
    {
        // These come first: if they cannot start, their ends of the pipes are closed, and nobody waits for
        // them.
        try
        {
            if (_plan.inputWriter)
                _streamThreads.emplace_back(&Run::feedInput, this, std::exchange(_plan.inputWriter, nullptr));
            if (_plan.capturedOutput)
                _streamThreads.emplace_back(
                    &Run::readOutput, this, std::exchange(_plan.capturedOutput, nullptr));
        }
        catch (std::system_error const&)
        {
            // As if the memory was too small for the output.
            auto const lock = std::scoped_lock { _state.mutex };
            _state.isTooLarge = true;
        }
        for (auto const index: std::views::iota(std::size_t { 0 }, _plan.stages.size()))
            startThread(index);
    }

    void Run::startThread(std::size_t index)
    {
        auto const name = _plan.stages[index].name;
        try
        {
            _stageThreads.emplace_back(&Run::runStage, this, index, std::exchange(_plan.stages[index], {}));
        }
        catch (std::system_error const& error)
        {
            note(index, notStarted(name, error.code().message()));
        }
    }

    void Run::feedInput(SharedStream const& writer)
    {
        feedPipe(writer->handle(), *_pipeline->input, _areStreamsStopping);
    }

    void Run::readOutput(SharedStream const& reader)
    {
        auto isTooLarge = false;
        try
        {
            auto lines = LineReader { reader->handle(), _areStreamsStopping };
            auto output = lines.all(_services->captureLimit);
            isTooLarge = output && output->size() > _services->captureLimit;
            auto const lock = std::scoped_lock { _state.mutex };
            _state.hasCaptureFailed = !output;
            if (output && !isTooLarge)
                _state.captured = *std::move(output);
        }
        catch (std::bad_alloc const&)
        {
            isTooLarge = true;
        }
        {
            auto const lock = std::scoped_lock { _state.mutex };
            _state.isCaptureComplete = true;
            _state.isTooLarge = _state.isTooLarge || isTooLarge;
        }
        _state.hasChanged.notify_all();
    }

    void Run::runStage(std::size_t index, PreparedStage stage)
    {
        auto ending = stage.command != nullptr ? runCommand(stage) : runProgram(index, stage);
        // Before the streams of a built-in command are closed: the stage in front of it then ends after it.
        note(index, std::move(ending));
    }

    Ending Run::runCommand(PreparedStage const& stage)
    {
        // The commands expect their name first.
        auto arguments = stage.arguments;
        arguments.emplace(arguments.begin(), stage.name);
        auto terminal = _services->terminal;
        terminal.inputIsTerminal =
            terminal.inputIsTerminal && stage.streams.input->handle() == _services->standard.input;
        if (terminal.sixel)
            terminal.sixel = [this, sixel = std::move(terminal.sixel)] {
                auto const lock = std::scoped_lock { _terminalMutex };
                return sixel();
            };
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
                                 .stop = _isStopping };
        auto ending = [&] {
            try
            {
                return endingOfCommand(stage.name, stage.command->run(context, arguments), context.written);
            }
            catch (std::exception const& error)
            {
                return failed(1, toValidUtf8(std::format("'{}' failed: {}", stage.name, error.what())));
            }
        }();
        ending.hasReadInput = context.reader && context.reader->hasEnded();
        return ending;
    }

    Ending Run::runProgram(std::size_t index, PreparedStage& stage)
    {
        auto config = platform::SpawnConfig {};
        config.program = std::move(stage.program);
        config.arguments = std::move(stage.arguments);
        config.stdinFd = stage.streams.input->handle();
        config.stdoutFd = stage.streams.output->handle();
        config.stderrFd = stage.streams.errors->handle();
        config.environmentOverlay = _pipeline->variables;
        auto const process = _services->processes.spawn(config);
        // The program has its own copies, or needs none. With these open, the stages around it would not
        // learn that it has ended.
        stage.streams = {};
        if (!process)
            return notStarted(stage.name,
                              process.error() == PlatformError::InvalidArgument
                                  ? "an argument for a batch file contains a line break"
                                  : core::platform::toString(process.error()));

        {
            auto const lock = std::scoped_lock { _state.mutex };
            _state.programs[index] = RunningProgram { .process = *process };
        }
        auto result = _services->processes.wait(*process);
        {
            auto const lock = std::scoped_lock { _state.mutex };
            if (auto const program = std::exchange(_state.programs[index], std::nullopt); program->result)
                result = *program->result;
        }
        if (!result)
            return failed(1, std::format("it is unknown how '{}' ended", stage.name));
        return endingOf(index, stage, *result);
    }

    Ending Run::endingOf(std::size_t index, PreparedStage const& stage, platform::WaitResult const& result)
    {
        if (!result.signaled && result.exitCode == 0)
            return {};
        if (stage.writesToPipe)
        {
            auto const byPipe =
                result.signaled ? result.signal == PipeSignal : result.exitCode == SignalBase + PipeSignal;
            if (_services->closedPipeRule == ClosedPipeRule::Signal ? byPipe : hasNextStoppedReading(index))
                return {};
        }
        if (result.signaled)
            return failed(SignalBase + result.signal,
                          std::format("'{}' was ended by signal {}", stage.name, result.signal));
        auto const code = toErrorCode(result.exitCode);
        return failed(code, std::format("'{}' failed with exit code {}", stage.name, code));
    }

    bool Run::hasNextStoppedReading(std::size_t index)
    {
        auto const lock = std::scoped_lock { _state.mutex };
        // Whoever has read everything ended because this stage did, and not the other way round, even if that
        // was noticed first.
        if (auto const& next = _state.endings[index + 1])
            return !next->hasReadInput;
        // It can have ended without its thread knowing yet. Whoever asks first gets the result.
        auto& next = _state.programs[index + 1];
        if (!next)
            return false;
        if (auto const ended = _services->processes.wait(next->process, platform::WaitFlag::NoHang); !ended)
            return true;
        else if (!ended->running)
            next->result = *ended;
        return next->result.has_value();
    }

    void Run::note(std::size_t index, Ending ending)
    {
        {
            auto const lock = std::scoped_lock { _state.mutex };
            ++_state.endedCount;
            _state.endings[index] = std::move(ending);
        }
        _state.hasChanged.notify_all();
    }

    void Run::endStages(std::unique_lock<std::mutex>& lock)
    {
        _state.stopCommands = true;
        auto const haveAllEnded = [this] {
            return _state.endedCount == _state.endings.size();
        };
        // A program can start while this runs, so it is told again and again.
        auto const deadline = std::chrono::steady_clock::now() + Patience;
        while (!haveAllEnded())
        {
            auto const signal = std::chrono::steady_clock::now() < deadline ? TerminateSignal : KillSignal;
            for (auto const& program: _state.programs)
                // If it has just ended, there is nothing left to do.
                if (program && !program->result)
                    std::ignore = _services->processes.sendSignal(program->process, signal);
            _state.hasChanged.wait_for(lock, std::chrono::milliseconds { 100 }, haveAllEnded);
        }
    }

    PipelineResult Run::result()
    {
        if (_state.isTooLarge)
            return TooLarge {};
        for (auto& ending: _state.endings | std::views::reverse)
            if (ending->hasFailed)
                return std::move(ending->error);

        if (_state.hasCaptureFailed)
            return CommandError { .code = 1, .message = "cannot read the output" };
        auto& output = _state.captured;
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
    auto const guard = ClosedPipeGuard {};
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
