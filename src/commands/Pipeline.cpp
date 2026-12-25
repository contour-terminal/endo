// SPDX-License-Identifier: Apache-2.0
#include <core/Utf8Path.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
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

#include <commands/BuiltinProcess.hpp>
#include <commands/CommandWord.hpp>
#include <commands/Endings.hpp>
#include <commands/InlineArgParser.hpp>
#include <commands/JobPlan.hpp>
#include <commands/Jobs.hpp>
#include <commands/Opening.hpp>
#include <commands/Patterns.hpp>
#include <commands/Pipeline.hpp>
#include <commands/PromptCommands.hpp>
#include <commands/Reader.hpp>
#include <commands/SystemText.hpp>
#include <commands/Table.hpp>
#include <platform/EnvironmentBlock.hpp>
#include <platform/Pipe.hpp>
#include <platform/PosixCompat.hpp>
#include <platform/ProcessEnding.hpp>
#include <platform/Streams.hpp>
#include <platform/WasmProgram.hpp>

namespace endo::commands
{

namespace
{
    using core::platform::NativeHandle;
    using core::platform::PlatformError;

    constexpr auto NotFound = int64_t { 127 };

    /// How often a pipeline asks for Ctrl-C.
    constexpr auto InterruptInterval = std::chrono::milliseconds { 50 };

    /// How much later than a program endo can learn of Ctrl-C.
    constexpr auto InterruptDelay = std::chrono::milliseconds { 100 };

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
        std::vector<CommandWord> arguments;          ///< Without the name; patterns are expanded.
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

        [[nodiscard]] StageSummary summary() const { return { .name = name, .writesToPipe = writesToPipe }; }
    };

    /// Each of these ends the pipeline before it has begun.
    using Refusal = std::variant<CommandError, Stopped, Abandoned>;

    /// How Ctrl-C ends the pipeline.
    /// @param press Not Interrupt::None.
    Refusal refusalOf(Interrupt press)
    {
        return press == Interrupt::Abandon ? Refusal { Abandoned {} } : Refusal { Stopped {} };
    }

    /// What is said if the program of the system must not get a word.
    std::string whyNotPassedOn(std::string_view name, WordNotPassedOn const& refused)
    {
        auto const start = std::format(
            "{0}: '{1}' comes from a value, so it cannot be passed to the {0} of the system, which would ",
            name,
            refused.word->text);
        if (!refused.would.empty())
            return start + std::string { refused.would };
        return start
               + std::format(
                   "take it as an option; write './{}' if it is a file, or {} if it is meant as an option",
                   refused.word->text,
                   refused.word->howToPassAsOption());
    }

    /// Where a word comes from that stands for itself.
    WordOrigin originOf(ArgumentKind kind)
    {
        switch (kind)
        {
            case ArgumentKind::Data: return WordOrigin::Data;
            case ArgumentKind::Split: return WordOrigin::Split;
            case ArgumentKind::Text:
            case ArgumentKind::Pattern: break;
        }
        return WordOrigin::Written;
    }

    /// Turns arguments into words.
    std::expected<std::vector<CommandWord>, Refusal> expandArguments(std::span<Argument const> arguments,
                                                                     Services& services)
    {
        auto result = std::vector<CommandWord> {};
        for (auto const& argument: arguments)
        {
            if (argument.kind != ArgumentKind::Pattern)
            {
                result.push_back(CommandWord { .text = argument.text, .origin = originOf(argument.kind) });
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
            std::ranges::transform(*files, std::back_inserter(result), [](std::string& file) {
                return CommandWord { .text = std::move(file) };
            });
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
            if (std::ranges::any_of(stages[index].arguments, hasZero, &CommandWord::text))
                return refuse(
                    std::format("cannot start '{}': an argument contains the code point 0", stage.name));
            if (std::ranges::any_of(stage.redirects, hasZero, &Redirect::target))
                return refuse("cannot open a file whose name contains the code point 0");
        }
        return std::nullopt;
    }

    constexpr auto WrongUsage = std::int64_t { 2 };

    /// A program from outside gets each word as it is. But if a command such as `timeout` runs the program of
    /// the system in place of a built-in command, no value may become an option that is none without it.
    /// @param command The command that runs a program.
    /// @param arguments Its arguments.
    /// @return What is said if that program must not get one of them.
    std::optional<std::string> whyNotRunBy(CommandDescription const& command,
                                           std::span<CommandWord const> arguments)
    {
        if (command.programOf == nullptr)
            return std::nullopt;
        auto const words = command.programOf(arguments);
        auto const* const replaced = words.empty() ? nullptr : findCommand(words.front().text);
        if (replaced == nullptr)
            return std::nullopt;
        return findWordNotPassedOn(*replaced, std::span { words }.subspan(1))
            .transform(
                [&](WordNotPassedOn const& refused) { return whyNotPassedOn(replaced->name, refused); });
    }

    /// Finds what runs a stage, and completes its arguments.
    std::expected<void, CommandError> findRunner(Stage const& stage,
                                                 Pipeline const& pipeline,
                                                 PreparedStage& prepared,
                                                 core::Environment const& environment,
                                                 Services const& services)
    {
        auto const notFound = [&] {
            return std::unexpected(CommandError {
                .code = NotFound,
                .message = std::format("'{}' was not found{}",
                                       stage.name,
                                       services.explainMissing ? services.explainMissing(stage.name) : "") });
        };
        auto rules = services.programRules;
        rules.scripts = platform::ScriptRule::RunByEndo;
        auto const programs = [&] {
            return platform::locatePrograms(
                stage.name, environment, services.files, rules, platform::SearchExtent::First);
        };
        auto found = std::vector<std::filesystem::path> {};
        if (stage.kind == StageKind::Builtin)
        {
            prepared.command = findCommand(stage.name);
            if (prepared.command == nullptr || prepared.command->run == nullptr)
                return notFound();
            // Most users mean the program of the system then, as with `ls -la`. Without one, the command says
            // what it does not know.
            if (wantsSystemProgram(*prepared.command, prepared.arguments))
                found = programs();
            // Nothing has run yet, also not for a job.
            if (!found.empty())
                if (auto const refused = findWordNotPassedOn(*prepared.command, prepared.arguments))
                    return std::unexpected(
                        CommandError { .code = WrongUsage, .message = whyNotPassedOn(stage.name, *refused) });
        }
        if (stage.kind == StageKind::Builtin && found.empty())
        {
            if (auto refused = whyNotRunBy(*prepared.command, prepared.arguments))
                return std::unexpected(CommandError { .code = WrongUsage, .message = std::move(*refused) });
            if (prepared.command->changesProcess && pipeline.placement == Placement::Background)
                return std::unexpected(
                    CommandError { .code = NotStarted,
                                   .message = std::format("'{}' cannot run in the background", stage.name) });
            return {};
        }

        prepared.command = nullptr;
        if (found.empty())
            found = programs();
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
            prepared.arguments.insert(prepared.arguments.begin(), CommandWord { .text = text });
            prepared.program = services.endoProgram;
        }
        else if (platform::isWebAssembly(services.files, prepared.program))
        {
            prepared.arguments.insert_range(
                prepared.arguments.begin(),
                writtenWords(platform::wasmRunnerArguments(prepared.program, pipeline.variables)));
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
    std::expected<SharedStream, Refusal> openTarget(Redirect const& redirect, Services& services)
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

        auto press = Interrupt::None;
        auto const file = openUnlessStopped(services.processes, *path, flags, [&] {
            press = services.takeInterrupt();
            return press != Interrupt::None;
        });
        // Ctrl-C can also make the system give up the wait.
        if (file && !*file && press == Interrupt::None)
            press = services.takeInterrupt();
        if (file && *file)
        {
            auto stream = own(**file);
            if (press == Interrupt::None)
                return stream;
        }
        if (press != Interrupt::None)
            return std::unexpected(refusalOf(press));
        return refuse(core::platform::toString(file->error()));
    }

    /// The files of all redirects by their stages, in the order of the redirects. Null for those that open
    /// none.
    using Targets = std::vector<std::vector<SharedStream>>;

    /// Opens the files of all redirects, in their order.
    std::expected<Targets, Refusal> openTargets(Pipeline const& pipeline, Services& services)
    {
        auto result = Targets {};
        for (auto const& stage: pipeline.stages)
        {
            auto& targets = result.emplace_back();
            for (auto const& redirect: stage.redirects)
            {
                if (!opensFile(redirect.kind))
                {
                    targets.emplace_back();
                    continue;
                }
                auto file = openTarget(redirect, services);
                if (!file)
                    return std::unexpected(std::move(file.error()));
                targets.push_back(*std::move(file));
            }
        }
        return result;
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
                case RedirectKind::OutputToErrors: streams.output = streams.errors; break;
            }
        }
    }

    /// Everything that is ready to start.
    struct Plan
    {
        std::vector<PreparedStage> stages;
        SharedStream inputWriter;    ///< Where the input goes; null if there is none.
        SharedStream capturedOutput; ///< Where the output comes from; null if it is not captured.
        TemporaryFile storedInput;   ///< Holds the input of a job.
    };

    /// Whether a pipeline becomes a job.
    /// @param stages Its stages, for which it is known what runs them.
    bool isJob(Pipeline const& pipeline, std::span<PreparedStage const> stages, Services const& services)
    {
        if (services.jobs == nullptr || pipeline.mode == OutputMode::Capture)
            return false;
        if (pipeline.placement == Placement::Background)
            return true;
        return services.jobs->canStop() && std::ranges::any_of(stages, [](PreparedStage const& stage) {
                   return stage.command == nullptr || stage.command->spawnsChild;
               });
    }

    /// Stores the input of a job in a file: a job can live longer than any thread that could write it.
    std::expected<SharedStream, CommandError> storeInput(std::string const& input,
                                                         Services const& services,
                                                         Plan& plan)
    {
        auto const refuse = [](std::string_view reason) {
            return std::unexpected(CommandError {
                .code = NotStarted, .message = std::format("cannot store the input: {}", reason) });
        };
        auto path = services.files.createTempFile("endo_input");
        if (!path)
            return refuse(path.error());
        plan.storedInput = TemporaryFile { services.files, *path };
        if (auto const written = services.files.writeFile(*path, input); !written)
            return refuse(written.error());
        auto const file = services.processes.openFile(*path, O_RDONLY);
        if (!file)
            return refuse(core::platform::toString(file.error()));
        return own(*file);
    }

    /// Creates the pipes between the stages.
    std::expected<void, CommandError> connectStages(Pipeline const& pipeline,
                                                    Services const& services,
                                                    Plan& plan)
    {
        auto next = borrow(services.standard.input);
        if (pipeline.input && isJob(pipeline, plan.stages, services))
        {
            auto stored = storeInput(*pipeline.input, services, plan);
            if (!stored)
                return std::unexpected(std::move(stored.error()));
            next = *std::move(stored);
        }
        else if (pipeline.input)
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
        // A press from before the start is meant for the script.
        if (auto const press = services.takeInterrupt(); press != Interrupt::None)
            return std::unexpected(refusalOf(press));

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
            if (auto found =
                    findRunner(pipeline.stages[index], pipeline, plan.stages[index], environment, services);
                !found)
                refusal = std::move(found.error());
        if (refusal)
            return std::unexpected(*std::move(refusal));

        if (auto connected = connectStages(pipeline, services, plan); !connected)
            return std::unexpected(std::move(connected.error()));
        auto targets = openTargets(pipeline, services);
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
        // One from meanwhile as well: no program would get it any more, and rule 3 would delete it.
        if (auto const press = services.takeInterrupt(); press != Interrupt::None)
            return std::unexpected(refusalOf(press));
        return plan;
    }

    // --- Running ---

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

        std::atomic<bool> isAbandoned =
            false; ///< Programs that have not started yet must not do so any more.
        std::atomic<bool> stopCommands = false; ///< Asks the built-in commands to end.
        std::atomic<bool> mustEnd = false;      ///< Asks commands that run a program to end that by force.
        std::atomic<std::size_t> presses = 0; ///< How often Ctrl-C was pressed, for commands that pass it on.
        std::atomic<bool> stopStreams = false; ///< Asks those who feed the input and read the output to end.

        platform::ProcessManager* processes = nullptr;                 ///< Never null. Outlives all threads.
        ClosedPipeRule closedPipeRule = ClosedPipeRule::Signal;        ///< When a stage has not failed.
        platform::SuspendKey suspendKey = platform::SuspendKey::Stops; ///< What Ctrl-Z does to programs.
        ProgramGroup programGroup = ProgramGroup::Shared;              ///< Where programs start.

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
                noteEnding(endings, index, std::move(ending));
                ++changes;
            }
            hasChanged.notify_all();
        }
    };

    /// Whether Ctrl-C ended a program, and not the program itself.
    bool wasInterrupted(platform::WaitResult const& result)
    {
        if (result.signaled)
            return result.signal == InterruptSignal;
        return result.exitCode == StoppedExitCode || result.exitCode == WindowsInterrupted;
    }

    /// Whom signals for a program are meant for.
    platform::SignalReach reachOf(ProgramGroup group)
    {
        return group == ProgramGroup::Own ? platform::SignalReach::Group : platform::SignalReach::Process;
    }

    /// Runs a program and waits for its end.
    Ending runProgram(State& state,
                      std::size_t index,
                      PreparedStage& stage,
                      platform::EnvironmentOverlay const& variables)
    {
        auto config = platform::SpawnConfig {};
        config.program = std::move(stage.program);
        config.arguments = textsOf(stage.arguments);
        config.stdinFd = stage.streams.input->handle();
        config.stdoutFd = stage.streams.output->handle();
        config.stderrFd = stage.streams.errors->handle();
        config.environmentOverlay = variables;
        config.suspendKey = state.suspendKey;
        if (state.programGroup == ProgramGroup::Own)
            config.processGroup = 0;
        if (state.isAbandoned)
            return {};
        auto const process = state.processes->spawn(config);
        // The program has its own copies, or needs none. With these open, the stages around it would not
        // learn that it has ended.
        stage.streams = {};
        if (!process)
            return notStarted(stage.name, process.error());

        {
            auto const lock = std::scoped_lock { state.mutex };
            state.programs[index] = *process;
        }
        // Until its result is taken, its number belongs to it, so that endStages() signals nobody else.
        std::ignore = state.processes->wait(*process, platform::WaitFlag::KeepEnded);
        auto const result = [&] {
            auto const lock = std::scoped_lock { state.mutex };
            state.programs[index].reset();
            return platform::takeEnded(*state.processes,
                                       *process,
                                       reachOf(state.programGroup),
                                       state.mustEnd ? platform::GroupRest::Ends
                                                     : platform::GroupRest::GoesOn);
        }();
        if (!result)
            return unknownEnding(stage.name);
        auto ending = endingOfProgram(stage.summary(), *result, state.closedPipeRule);
        ending.wasInterrupted = wasInterrupted(*result);
        ending.wasSignaled = result->signaled;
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

    /// What the commands ask the jobs for. `kill %1` needs the group of the job.
    ShellHooks hooksOf(Jobs* jobs)
    {
        return ShellHooks { .jobGroup = [jobs](int number) { return jobs->groupOf(number); },
                            .childEnded = [](platform::WaitResult const&, int) {} };
    }

    /// Everything but the terminal for a built-in command in this process.
    Context contextOf(PreparedStage const& stage,
                      Pipeline const& pipeline,
                      Services& services,
                      core::tui::ClipboardWriter& clipboard,
                      std::function<bool()> const& stop)
    {
        return Context { .files = services.files,
                         .workingDirectory = services.workingDirectory,
                         .environment = services.environment,
                         .variables = pipeline.variables,
                         .processes = services.processes,
                         .endoProgram = services.endoProgram,
                         .processList = services.processList,
                         .system = services.system,
                         .highlighters = services.highlighters,
                         .clipboard = clipboard,
                         .input = stage.streams.input->handle(),
                         .output = stage.streams.output->handle(),
                         .errors = stage.streams.errors->handle(),
                         .stop = stop,
                         .variablesToChange = &services.environment,
                         .explainMissingFolder = &services.explainMissingFolder };
    }

    /// The ending of a built-in command that threw an exception.
    Ending endingOfException(std::string_view name, std::exception const& error)
    {
        return failed(1, toValidUtf8(std::format("'{}' failed: {}", name, error.what())));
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
        std::optional<ShellHooks> _hooks;         ///< Only if there are jobs.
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
        _state->programGroup = services.programGroup;
        // Where there are jobs, only those can be stopped: nobody could continue a program that endo waits
        // for.
        if (services.jobs != nullptr)
        {
            _state->suspendKey = platform::SuspendKey::Ignored;
            _hooks = hooksOf(services.jobs);
        }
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
        auto const lacksReader = [&] {
            // Programs that nobody waits for any more can still note how they end.
            auto const lock = std::scoped_lock { _state->mutex };
            return std::ranges::any_of(_state->endings,
                                       [](auto const& ending) { return ending && ending->lacksReader; });
        }();
        if (lacksReader && _services->readerIsGone)
            _services->readerIsGone();
        if (stopped)
            return *std::move(stopped);
        if (_services->jobs != nullptr && _pipeline->mode != OutputMode::Capture)
            _services->jobs->noteEnd(_state->endings);
        return result();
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
        arguments.insert(arguments.begin(), CommandWord { .text = stage.name });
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
            auto context = contextOf(
                stage, *_pipeline, *_services, clipboard, runsProgram ? isPressedAgain : _isStopping);
            context.terminal = std::move(terminal);
            context.mustEnd = [this] {
                return _state->mustEnd.load();
            };
            context.shell = _hooks ? &*_hooks : nullptr;
            if (_services->programGroup == ProgramGroup::Own)
                context.childGroup = ChildGroup::AlwaysOwn;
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
            return endingOfException(stage.name, error);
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
            {
                _state->isAbandoned = true;
                return Abandoned {};
            }
            if (press == Interrupt::End)
            {
                endStages(lock);
                return Stopped {};
            }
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
        // On Windows the note of such a press can come even later than this. It then stays for the next
        // question. Programs that went on have dealt with it themselves. Built-in commands never do: one that
        // was faster than Ctrl-C has not handled it.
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
        _state->mustEnd = true;
        auto const reach = reachOf(_state->programGroup);
        // A program can start while this runs, so it is told again and again.
        auto const deadline = std::chrono::steady_clock::now() + platform::EndPatience;
        while (!_state->haveAllEnded())
        {
            auto const signal = std::chrono::steady_clock::now() < deadline ? SIGTERM : SIGKILL;
            for (auto const& program: _state->programs)
                if (program)
                    platform::signalProcess(_services->processes, *program, reach, signal);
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
            // Commands that run a program end only with that. So Interrupt::Abandon waits for a program under
            // `timeout` that ignores Ctrl-C until that ends. This is accepted, since it is rare.
            ++_state->presses;
            _state->hasChanged.wait_for(lock, InterruptInterval);
        }
    }

    PipelineResult Run::result()
    {
        if (_state->isTooLarge)
            return TooLarge {};
        if (auto error = errorOf(_state->endings))
            return *std::move(error);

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

    // --- Jobs ---

    /// Runs a command that changes this process.
    Ending runHere(PreparedStage const& stage, Pipeline const& pipeline, Services& services)
    {
        auto const isStopping = std::function<bool()> { [] { return false; } };
        auto arguments = stage.arguments;
        arguments.insert(arguments.begin(), CommandWord { .text = stage.name });
        try
        {
            auto clipboard = services.makeClipboard();
            auto context = contextOf(stage, pipeline, services, clipboard, isStopping);
            return endingOfCommand(stage, context, runCommand(*stage.command, context, arguments));
        }
        catch (std::exception const& error)
        {
            return endingOfException(stage.name, error);
        }
    }

    /// What to start for a stage of a job.
    platform::SpawnConfig configOf(PreparedStage& stage, Pipeline const& pipeline, Services const& services)
    {
        auto config = platform::SpawnConfig {};
        config.stdinFd = stage.streams.input->handle();
        config.stdoutFd = stage.streams.output->handle();
        config.stderrFd = stage.streams.errors->handle();
        // The variables are for programs, so only a command that starts one gets them.
        if (stage.command == nullptr || stage.command->spawnsChild)
            config.environmentOverlay = pipeline.variables;
        if (stage.command == nullptr)
        {
            config.program = std::move(stage.program);
        }
        else
        {
            config.program = services.endoProgram;
            // Only the words themselves can be passed, so where the data ones are goes with the option.
            config.arguments = { builtinOption(stage.arguments), stage.name };
        }
        config.arguments.append_range(textsOf(stage.arguments));
        return config;
    }

    /// The text of a pipeline whose text is not known.
    std::string describe(std::span<PreparedStage const> stages)
    {
        auto text = std::string {};
        for (auto const& stage: stages)
        {
            text += text.empty() ? stage.name : " | " + stage.name;
            for (auto const& argument: stage.arguments)
                text += " " + argument.text;
        }
        return text;
    }

    PipelineResult runJob(Pipeline const& pipeline, Services& services, Plan plan)
    {
        auto job = JobPlan { .text = pipeline.text.empty() ? describe(plan.stages) : pipeline.text,
                             .input = std::move(plan.storedInput),
                             .placement = pipeline.placement,
                             .closedPipeRule = services.closedPipeRule,
                             .startThread = services.startThread };
        for (auto& stage: plan.stages)
        {
            auto& planned = job.stages.emplace_back();
            planned.summary = stage.summary();
            if (stage.command != nullptr && stage.command->changesProcess)
            {
                planned.runHere = [&pipeline, &services, own = std::move(stage)] {
                    return runHere(own, pipeline, services);
                };
                continue;
            }
            planned.config = configOf(stage, pipeline, services);
            planned.streams = std::make_shared<Streams const>(std::move(stage.streams));
        }
        return services.jobs->start(std::move(job),
                                    { .take = services.takeInterrupt, .note = services.noteInterrupt });
    }

    /// The arguments of a command, or how the pipeline ends without them.
    PipelineResult resultOf(Refusal refusal)
    {
        return std::visit(
            [](auto& reason) -> PipelineResult {
                if constexpr (std::is_same_v<std::remove_reference_t<decltype(reason)>, CommandError>)
                    reason.message = toValidUtf8(std::move(reason.message));
                return std::move(reason);
            },
            refusal);
    }

    /// Runs a pipeline for which everything is prepared.
    PipelineResult runPrepared(Pipeline const& pipeline, Services& services, Plan plan)
    {
        if (isJob(pipeline, plan.stages, services))
            return runJob(pipeline, services, std::move(plan));
        return Run { pipeline, services, std::move(plan) }.execute();
    }

    /// Does the work of a command of the prompt that is the only stage and writes to the standard output.
    PipelineResult runAlone(Stage const& stage, std::span<CommandWord const> arguments, Services& services)
    {
        auto const place = core::platform::isTerminal(services.standard.output) ? OutputPlace::Terminal
                                                                                : OutputPlace::Elsewhere;
        auto result = runPromptCommand(stage.name, arguments, services, place);
        auto const* const text = std::get_if<std::string>(&result);
        if (text == nullptr)
            return result;
        auto const written = platform::writeAll(services.standard.output, *text);
        if (written == platform::WriteResult::Closed && services.readerIsGone)
            services.readerIsGone();
        if (written == platform::WriteResult::Failed)
            return CommandError { .code = 1,
                                  .message = std::format("'{}' could not write its output", stage.name) };
        return std::string {};
    }

    /// Sets the input of a job that was prepared with an empty one.
    std::expected<void, CommandError> fillStoredInput(Plan const& plan,
                                                      std::string_view text,
                                                      Services const& services)
    {
        // The job has the file open already, so it has to stay the same one.
        auto const file = services.processes.openFile(plan.storedInput.path(), O_WRONLY);
        if (!file || platform::writeAll(own(*file)->handle(), text) != platform::WriteResult::Complete)
            return std::unexpected(
                CommandError { .code = NotStarted, .message = "cannot store the input of the commands" });
        return {};
    }

    /// Runs a pipeline whose first stage is a command of the prompt. That has an effect only once everything
    /// else is ready to start.
    PipelineResult runFromPrompt(Pipeline const& pipeline, Services& services)
    {
        auto const& first = pipeline.stages.front();
        if (pipeline.placement == Placement::Background)
            return CommandError { .code = NotStarted,
                                  .message = std::format("'{}' cannot run in the background", first.name) };
        auto const arguments = expandArguments(first.arguments, services);
        if (!arguments)
            return resultOf(arguments.error());
        auto const isAlone = pipeline.stages.size() == 1;
        if (isAlone && first.redirects.empty() && pipeline.mode == OutputMode::Print)
            return runAlone(first, *arguments, services);

        // The rest runs as if `cat` had written the text.
        auto rest = pipeline;
        rest.input.emplace();
        if (first.redirects.empty() && !isAlone)
        {
            rest.stages.erase(rest.stages.begin());
        }
        else
        {
            auto& stage = rest.stages.front();
            stage.name = "cat";
            stage.arguments.clear();
            std::erase_if(stage.redirects,
                          [](Redirect const& redirect) { return redirect.kind == RedirectKind::Input; });
        }
        auto plan = prepare(rest, services);
        if (!plan)
            return resultOf(std::move(plan.error()));

        auto result = runPromptCommand(first.name, *arguments, services, OutputPlace::Elsewhere);
        auto* const text = std::get_if<std::string>(&result);
        if (text == nullptr)
            return result;
        rest.input = std::move(*text);
        if (isJob(rest, plan->stages, services))
            if (auto const filled = fillStoredInput(*plan, *rest.input, services); !filled)
                return filled.error();
        return runPrepared(rest, services, *std::move(plan));
    }

    bool isFromPrompt(Stage const& stage)
    {
        return stage.kind == StageKind::Builtin && isPromptCommand(stage.name);
    }
} // namespace

PipelineResult run(Pipeline const& pipeline, Services& services)
{
    if (isFromPrompt(pipeline.stages.front()))
        return runFromPrompt(pipeline, services);
    if (auto const other = std::ranges::find_if(pipeline.stages, isFromPrompt);
        other != pipeline.stages.end())
        return CommandError { .code = NotStarted,
                              .message = std::format("'{}' can only be the first command", other->name) };
    if (pipeline.placement == Placement::Background && services.jobs == nullptr)
        return CommandError { .code = NotStarted, .message = "nothing can run in the background here" };
    auto plan = prepare(pipeline, services);
    if (!plan)
        return resultOf(std::move(plan.error()));
    return runPrepared(pipeline, services, *std::move(plan));
}

} // namespace endo::commands
