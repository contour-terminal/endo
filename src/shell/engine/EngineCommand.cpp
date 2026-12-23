// SPDX-License-Identifier: Apache-2.0
#include <shell/CompileCommand.hpp>
#include <shell/SixelCapability.hpp>
#include <shell/TTY.hpp>
#include <shell/engine/Engine.hpp>
#include <shell/engine/EngineCommand.hpp>
#include <shell/engine/PromptLines.hpp>
#include <shell/engine/TerminalDisplay.hpp>
#include <shell/output/MistakeFormatter.hpp>
#include <shell/output/TableOutput.hpp>
#include <shell/ui/SyntaxHighlighter.hpp>

#include <http/HttpClient.hpp>

#include <core/Overloaded.hpp>
#include <core/Random.hpp>
#include <core/platform/Clock.hpp>
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/WorkingDirectory.hpp>
#include <core/tui/ClipboardWriter.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>
#include <core/tui/TerminalChannel.hpp>

#include <atomic>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Compiler.hpp>
#include <commands/CommandError.hpp>
#include <commands/Jobs.hpp>
#include <commands/PipeSupport.hpp>
#include <commands/Pipeline.hpp>
#include <commands/PromptCommands.hpp>
#include <commands/Reader.hpp>
#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/prompt/Prompt.hpp>
#include <platform/InstallPaths.hpp>
#include <platform/Process.hpp>
#include <platform/ProcessProvider.hpp>
#include <platform/Streams.hpp>
#include <platform/SystemInformation.hpp>
#include <runtime/Host.hpp>
#include <runtime/Session.hpp>
#include <runtime/natives/Library.hpp>
#include <typedtree/Text.hpp>
#include <typedtree/Tree.hpp>

namespace endo::engine
{

namespace
{

    /// The exit code of a program that Ctrl-C ended.
    constexpr auto CancelledExitCode = 130;

    /// The exit code of a program that was stopped because nobody reads its output: that of one that ended
    /// by `SIGPIPE`.
    constexpr auto NobodyReadsExitCode = 141;

    /// Whether Ctrl-C was pressed and nobody has asked yet. Set by a handler of signals, so it is global.
    constinit std::atomic<bool> wasPressed = false;

    /// The handler of Ctrl-C while lines run.
    void noteInterrupt(int signal)
    {
        // Windows forgets the handler with each press.
        std::ignore = std::signal(signal, noteInterrupt);
        wasPressed = true;
    }

    /// Lets a program use the standard streams of this process. Output for anything but a terminal is
    /// collected and written in large pieces, but always before errors that come after it.
    class ProcessHost final: public runtime::Host
    {
      public:
        /// @param streams Where to write to.
        explicit ProcessHost(commands::StandardHandles const& streams):
            _streams { streams }, _mostKept { core::platform::isTerminal(streams.output) ? 0 : MostKept }
        {
            _kept.reserve(_mostKept);
        }

        ProcessHost(ProcessHost const&) = delete;
        ProcessHost(ProcessHost&&) = delete;
        ProcessHost& operator=(ProcessHost const&) = delete;
        ProcessHost& operator=(ProcessHost&&) = delete;

        ~ProcessHost() override { std::ignore = ProcessHost::flush(); }

        [[nodiscard]] platform::WriteResult write(runtime::Stream stream,
                                                  std::string_view text) noexcept override
        {
            if (stream == runtime::Stream::Error)
            {
                auto const output = flush();
                auto const errors = platform::writeAll(_streams.errors, text);
                return output == platform::WriteResult::Closed ? output : errors;
            }
            if (text.size() <= _mostKept - _kept.size())
            {
                _kept += text;
                return platform::WriteResult::Complete;
            }
            if (auto const result = flush(); result != platform::WriteResult::Complete)
                return result;
            if (text.size() > _mostKept)
                return platform::writeAll(_streams.output, text);
            _kept += text;
            return platform::WriteResult::Complete;
        }

        [[nodiscard]] platform::WriteResult flush() noexcept override
        {
            auto const result = platform::writeAll(_streams.output, _kept);
            _kept.clear();
            return result;
        }

        /// Reports a press only if noteInterrupt() handles the signal. Otherwise Ctrl-C ends the process at
        /// once.
        [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override
        {
            return wasPressed.exchange(false) ? runtime::CtrlC::Pressed : runtime::CtrlC::NotPressed;
        }

      private:
        /// How many bytes of output are kept at most.
        static constexpr auto MostKept = std::size_t { 64 } * 1024;

        commands::StandardHandles _streams;
        std::size_t _mostKept; ///< How much is kept: nothing for a terminal.
        std::string _kept;     ///< Output to be written. Has all of its memory from the start.
    };

#if defined(_WIN32)
    using NativeTTY = WindowsTTY;
    using NativeProcessManager = platform::WindowsProcessManager;
#else
    using NativeTTY = RealTTY;
    using NativeProcessManager = platform::PosixProcessManager;
#endif

    /// Gets files from the network. libcurl is only set up for a program that does this.
    class Downloader final: public runtime::natives::Downloader
    {
      public:
        [[nodiscard]] std::expected<int64_t, std::string> download(
            std::string const& url,
            std::filesystem::path const& file,
            runtime::natives::StopQuestion const& stop) override
        {
            auto const client = http::HttpClient {};
            return runtime::natives::HttpDownloader { client }.download(url, file, stop);
        }
    };

    /// The system endo runs on, for the library and the commands of a session. Both work with the same
    /// environment variables and the same working directory, so `Env.set` counts for programs, and `cd` for
    /// files.
    class System
    {
      public:
        /// @param tty The terminal; must outlive this object.
        /// @param arguments What the program was started with.
        System(TTY& tty, std::vector<std::string> arguments):
            _arguments { std::move(arguments) }, _tty { tty }
        {
            // A new registry refuses only names that core::tui ships itself, and endo's is none of them.
            std::ignore = _highlighters.registerLanguage(endoLanguageDefinition());
        }

        /// What a session needs to run commands. It refers to this object.
        [[nodiscard]] commands::Services services()
        {
            auto const size = _tty.getSize().value_or(TerminalSize {});
            return {
                .files = _files,
                .workingDirectory = *_directory,
                .environment = *_variables,
                .processes = _processes,
                .processList = *_processList,
                .system = platform::nativeSystemInformation(),
                .highlighters = _highlighters,
                .makeClipboard =
                    [] {
                        return core::tui::ClipboardWriter { core::tui::openControllingTerminal,
                                                            core::platform::defaultSteadyClock() };
                    },
                .terminal = { .columns = size.cols,
                              .rows = size.rows,
                              .widthInPixels = size.xpixel,
                              .heightInPixels = size.ypixel,
                              .inputIsTerminal = _tty.isTerminal(),
                              .hyperlinks = true,
                              .sixel = [this] { return _sixel.supportsSixel(); } },
                .endoProgram = platform::executablePath().value_or("endo"),
                .standard = { .input = _tty.inputFd(), .output = _tty.outputFd(), .errors = _tty.errorFd() },
                .takeInterrupt = {},
            };
        }

        /// The native functions of a session.
        [[nodiscard]] runtime::natives::Library& library() noexcept { return _library; }

      private:
        std::vector<std::string> _arguments;
        TTY& _tty;
        core::platform::FileSystem& _files = core::platform::NativeFileSystem::instance();
        platform::ProcessManager& _processes = NativeProcessManager::instance();
        std::unique_ptr<core::platform::ProcessEnvironment> _variables =
            core::platform::nativeProcessEnvironment();
        std::unique_ptr<core::platform::WorkingDirectory> _directory =
            core::platform::nativeWorkingDirectory();
        std::unique_ptr<platform::ProcessProvider> _processList = platform::createNativeProcessProvider();
        core::tui::SyntaxHighlighterRegistry _highlighters;
        TerminalSixelCapability _sixel { _tty, *_variables };

        std::unique_ptr<runtime::natives::EntryReader> _entries = runtime::natives::nativeEntryReader();
        std::unique_ptr<runtime::natives::ProcessControl> _control = runtime::natives::nativeProcessControl();
        Downloader _downloader;
        runtime::natives::NetRequestServer _server;
        runtime::natives::ThreadPauser _pauser;
        /// Refers to the members before it.
        runtime::natives::Library _library { {
            .variables = *_variables,
            .files = _files,
            .directory = *_directory,
            .entries = *_entries,
            .manager = _processes,
            .provider = *_processList,
            .control = *_control,
            .downloader = _downloader,
            .server = _server,
            .steady = core::platform::defaultSteadyClock(),
            .wall = core::platform::defaultSystemWallClock(),
            .pauser = _pauser,
            .random = core::systemRandom(),
            .conventions = runtime::natives::nativeSystemConventions(),
            .colors = core::platform::isTerminal(_tty.outputFd()) ? runtime::natives::Colors::Yes
                                                                  : runtime::natives::Colors::No,
            .arguments = _arguments,
        } };
    };

    /// What shows the values of a program. Nothing can change the settings of listings yet, since the
    /// properties of the shell are missing.
    TerminalDisplay displayOf(TTY const& tty, core::tui::SyntaxHighlighterRegistry const& highlighters)
    {
        return TerminalDisplay { tty, highlighters, [] { return ListingSettings {}; } };
    }

    /// Says why a program failed, unless it did that itself.
    /// @param file The file of the tree.
    /// @param ending How the program ended.
    /// @return The exit code.
    int report(std::string_view file, runtime::Ending const& ending)
    {
        return std::visit(core::Overloaded {
                              [](runtime::Completed const&) { return EXIT_SUCCESS; },
                              [](runtime::Failure const& failure) {
                                  // A command typed at the prompt is in no file.
                                  auto const place = failure.file.empty() ? std::string {}
                                                                          : std::format("{}:{}:{}: ",
                                                                                        failure.file,
                                                                                        failure.range.line,
                                                                                        failure.range.column);
                                  std::println(stderr, "{}check failed: {}", place, toString(failure.kind));
                                  return EXIT_FAILURE;
                              },
                              [&](runtime::RuntimeFailure const& failure) {
                                  std::println(stderr, "{}: check failed: {}", file, failure.message);
                                  return EXIT_FAILURE;
                              },
                              [&](runtime::Failed const& failed) {
                                  if (!failed.message.empty())
                                      std::println(stderr, "{}", failed.message);
                                  return failed.code;
                              },
                              [](runtime::Exited const& exited) { return exited.code; },
                              [](runtime::Cancelled const&) { return CancelledExitCode; },
                              [](runtime::NobodyReads const&) { return NobodyReadsExitCode; },
                              // Only calls of kept functions end like this, not programs.
                              [](runtime::LimitReached const&) { return EXIT_FAILURE; },
                              [&](runtime::Abandoned const& abandoned) {
                                  std::println(stderr, "{}: {}", file, abandoned.reason);
                                  return EXIT_FAILURE;
                              },
                          },
                          ending);
    }

} // namespace

int runTreeFile(TTY& tty, std::string_view path, std::span<char const* const> arguments)
{
    auto const fail = [](std::string_view message) {
        std::println(stderr, "endo: {}", message);
        return EXIT_FAILURE;
    };

    auto const text = compile::readScriptSource(path);
    if (!text)
        return fail(text.error());

    auto const tree = typedtree::fromText(*text);
    if (!tree)
    {
        for (auto const& error: tree.error())
            std::println(stderr, "{}:{}:{}: {}", path, error.line, error.column, error.message);
        return EXIT_FAILURE;
    }

    auto module = codegen::compile(*tree, {});
    if (!module)
        return fail(module.error().message);

    commands::ignoreClosedPipes();
    auto system = System { tty, { arguments.begin(), arguments.end() } };
    auto options = runtime::SessionOptions {};
    options.library = &system.library();
    options.commands.emplace(system.services());
    auto display = displayOf(tty, options.commands->highlighters);
    options.display = &display;
    auto host = ProcessHost { options.commands->standard };
    auto session = runtime::Session::create(options, host);
    if (!session)
        return fail(session.error());

    auto const ending = session->run(*std::move(module));
    // What the program printed comes before why it failed.
    std::ignore = host.flush();
    return ending ? report(path, *ending) : fail(ending.error());
}

namespace
{
    /// The commands of the prompt that need a shell: there is none.
    class NoShell final: public commands::PromptCommands
    {
      public:
        [[nodiscard]] std::expected<std::string, commands::CommandError> run(
            commands::PromptRequest /*request*/, std::span<std::string const> /*arguments*/) override
        {
            return std::unexpected { commands::CommandError {
                .code = EXIT_FAILURE, .message = "this command needs the interactive shell" } };
        }

        void setUserVariable(std::string_view /*name*/, std::string_view /*value*/) override {}
    };
} // namespace

int runLines(TTY& tty)
{
    auto system = System { tty, {} };
    auto services = system.services();
    std::ignore = std::signal(SIGINT, noteInterrupt);
    services.noteInterrupt = [] {
        wasPressed = true;
    };
    auto host = ProcessHost { services.standard };
    // Without a terminal of their own: `&` works, Ctrl-Z does not.
    auto jobs = commands::Jobs { services.processes, nullptr };
    services.jobs = &jobs;
    auto shell = NoShell {};
    services.promptCommands = &shell;
    auto display = displayOf(tty, services.highlighters);
    auto engine = Engine::create(
        { .host = host, .library = system.library(), .services = services, .display = &display });
    if (!engine)
    {
        std::println(stderr, "endo: {}", engine.error());
        return EXIT_FAILURE;
    }
    auto frontEnd = frontend::PromptFrontEnd { frontend::Catalogue::builtIn(), services.files, {} };
    auto const trees = treesOf(frontEnd);
    auto const noColor = services.environment.get("NO_COLOR").value_or("");
    auto messages = TerminalMessages {
        host, tty.isStderrTerminal() && noColor.empty() ? LineColors { &highlightColors } : LineColors {}
    };
    auto lines = PromptLines { *engine, *trees, services.workingDirectory, messages };

    // Read without a buffer: what follows a line belongs to the commands in it.
    auto const goOn = std::function<bool()> { [] { return false; } };
    auto exitCode = EXIT_SUCCESS;
    auto shellExit = std::optional<int> {};
    auto text = std::string {};
    while (!shellExit)
    {
        auto const line = commands::readSingleLine(services.standard.input, goOn);
        if (!line || line->empty())
            break;
        text += *line;
        auto const result = lines.runLine(text);
        if (result.status == frontend::InputStatus::Incomplete)
            continue;
        text.clear();
        if (result.status != frontend::InputStatus::Empty)
            exitCode = result.exitCode;
        shellExit = result.shellExit;
    }
    if (!text.empty())
    {
        lines.refuseIncomplete(text);
        exitCode = EXIT_FAILURE;
    }
    std::ignore = engine->leaveAll();
    std::ignore = host.flush();
    return shellExit.value_or(exitCode);
}

int runTreeFile(std::string_view path, std::span<char const* const> arguments)
{
    return runTreeFile(NativeTTY::instance(), path, arguments);
}

int runLines()
{
    return runLines(NativeTTY::instance());
}

} // namespace endo::engine
