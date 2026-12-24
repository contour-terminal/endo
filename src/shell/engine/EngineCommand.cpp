// SPDX-License-Identifier: Apache-2.0
#include <shell/CompileCommand.hpp>
#include <shell/SixelCapability.hpp>
#include <shell/TTY.hpp>
#include <shell/engine/Engine.hpp>
#include <shell/engine/EngineCommand.hpp>
#include <shell/engine/PromptLines.hpp>
#include <shell/ui/SyntaxHighlighter.hpp>

#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/WorkingDirectory.hpp>

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <iterator>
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

#include <codegen/CompiledModule.hpp>
#include <codegen/Compiler.hpp>
#include <commands/CommandError.hpp>
#include <commands/Jobs.hpp>
#include <commands/Pipeline.hpp>
#include <commands/PromptCommands.hpp>
#include <commands/Reader.hpp>
#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/prompt/Prompt.hpp>
#include <frontend/prompt/PromptFeed.hpp>
#include <platform/InstallPaths.hpp>
#include <platform/Streams.hpp>
#include <program/Library.hpp>
#include <program/Program.hpp>
#include <program/System.hpp>
#include <runtime/Host.hpp>
#include <typedtree/Text.hpp>

namespace endo::engine
{

namespace
{

    /// What the names of files with a typed tree end with. Every other file has source.
    constexpr auto TreeExtension = std::string_view { ".tree" };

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
#else
    using NativeTTY = RealTTY;
#endif

    /// The terminal of endo, and the variables and the directory that programs and commands share.
    struct Terminal
    {
        TTY& tty = NativeTTY::instance();
        std::unique_ptr<core::platform::ProcessEnvironment> variables =
            core::platform::nativeProcessEnvironment();
        std::unique_ptr<core::platform::WorkingDirectory> directory =
            core::platform::nativeWorkingDirectory();
        TerminalSixelCapability sixel { tty, *variables };
    };

    /// The surroundings of a program that has the terminal of endo.
    /// @param terminal The terminal; must outlive the program.
    /// @param arguments What the program was started with.
    [[nodiscard]] program::System::Surroundings surroundingsOf(Terminal& terminal,
                                                               std::span<char const* const> arguments)
    {
        auto& tty = terminal.tty;
        auto const size = tty.getSize().value_or(TerminalSize {});
        return {
            .variables = *terminal.variables,
            .directory = *terminal.directory,
            .terminal = { .columns = size.cols,
                          .rows = size.rows,
                          .widthInPixels = size.xpixel,
                          .heightInPixels = size.ypixel,
                          .inputIsTerminal = tty.isTerminal(),
                          .hyperlinks = true,
                          .sixel = [&sixel = terminal.sixel] { return sixel.supportsSixel(); } },
            .standard = { .input = tty.inputFd(), .output = tty.outputFd(), .errors = tty.errorFd() },
            .endoProgram = platform::executablePath().value_or("endo"),
            .colors = core::platform::isTerminal(tty.outputFd()) ? runtime::natives::Colors::Yes
                                                                 : runtime::natives::Colors::No,
            .arguments = { arguments.begin(), arguments.end() },
            .languages = { endoLanguageDefinition() },
        };
    }

    /// Messages for standard error, one for each line.
    using Messages = std::vector<std::string>;

    [[nodiscard]] Messages linesOf(std::vector<frontend::Diagnostic> const& diagnostics)
    {
        auto lines = Messages {};
        std::ranges::transform(diagnostics, std::back_inserter(lines), program::toLine);
        return lines;
    }

    void print(Messages const& messages)
    {
        for (auto const& message: messages)
            std::println(stderr, "{}", message);
    }

    /// Reads and compiles a file with a typed tree.
    [[nodiscard]] std::expected<program::Program, Messages> compileTree(std::string_view path)
    {
        auto const text = compile::readScriptSource(path);
        if (!text)
            return std::unexpected { Messages { std::format("endo: {}", text.error()) } };

        auto const tree = typedtree::fromText(*text);
        if (!tree)
        {
            auto lines = Messages {};
            for (auto const& error: tree.error())
                lines.push_back(std::format("{}:{}:{}: {}", path, error.line, error.column, error.message));
            return std::unexpected { std::move(lines) };
        }

        auto module = codegen::compile(*tree, {});
        if (!module)
            return std::unexpected { Messages { std::format("endo: {}", module.error().message) } };
        auto modules = std::vector<codegen::CompiledModule> {};
        modules.push_back(*std::move(module));
        return program::link(std::move(modules), program::LibraryCompiler::instance())
            .transform_error(
                [](std::string const& error) { return Messages { std::format("endo: {}", error) }; });
    }

    /// Reads and compiles a file with source. A `#!` line stays: it is a comment, and the places count it.
    [[nodiscard]] std::expected<program::Program, Messages> compileSource(std::string_view name)
    {
        auto const& files = core::platform::NativeFileSystem::instance();
        auto const path = std::filesystem::path { name };
        auto source = files.readFile(path);
        if (!source)
            return std::unexpected { Messages { std::format("endo: {}: {}", name, source.error()) } };

        auto modules = frontend::FileModuleSource { files, {} };
        return program::compile(path, *std::move(source), modules, program::LibraryCompiler::instance())
            .transform_error(
                [](program::Rejection const& rejection) { return linesOf(rejection.diagnostics); });
    }

} // namespace

int runFile(std::string_view path, std::span<char const* const> arguments)
{
    auto program = path.ends_with(TreeExtension) ? compileTree(path) : compileSource(path);
    if (!program)
    {
        print(program.error());
        return EXIT_FAILURE;
    }
    print(linesOf(program->warnings));

    auto terminal = Terminal {};
    auto surroundings = surroundingsOf(terminal, arguments);
    auto host = ProcessHost { surroundings.standard };
    auto system = program::System { std::move(surroundings) };
    auto const ending = system.createSession(host).and_then(
        [&](runtime::Session session) { return program::run(session, *std::move(program)); });
    // What the program printed comes before why it failed.
    std::ignore = host.flush();
    if (!ending)
    {
        print({ std::format("endo: {}", ending.error()) });
        return EXIT_FAILURE;
    }

    auto const [code, message] = program::exitOf(*ending, path);
    if (!message.empty())
        print({ message });
    return code;
}

namespace
{
    /// Writes messages to standard error, after all output that came before.
    class PlainMessages final: public PromptMessages
    {
      public:
        /// @param host Writes them; must outlive this object.
        explicit PlainMessages(ProcessHost& host) noexcept: _host { &host } {}

        void show(frontend::Diagnostic const& diagnostic, std::string_view source) override
        {
            write(frontend::formatDiagnostic(diagnostic, source));
        }

        void show(std::string_view text) override { write(std::format("{}\n", text)); }

      private:
        void write(std::string const& text) { std::ignore = _host->write(runtime::Stream::Error, text); }

        ProcessHost* _host;
    };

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

int runLines()
{
    auto terminal = Terminal {};
    auto system = program::System { surroundingsOf(terminal, {}) };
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
    auto engine = Engine::create({ .host = host,
                                   .library = system.library(),
                                   .modules = program::LibraryCompiler::instance(),
                                   .services = services });
    if (!engine)
    {
        std::println(stderr, "endo: {}", engine.error());
        return EXIT_FAILURE;
    }
    auto frontEnd = frontend::PromptFrontEnd { frontend::Catalogue::builtIn(), services.files, {} };
    auto const trees = treesOf(frontEnd);
    auto messages = PlainMessages { host };
    auto lines = PromptLines { *engine, *trees, services.workingDirectory, messages };

    // Read without a buffer: what follows a line belongs to the commands in it.
    auto const goOn = std::function<bool()> { [] { return false; } };
    auto exitCode = EXIT_SUCCESS;
    auto shellExit = std::optional<int> {};
    auto feed = frontend::PromptFeed { frontEnd };
    auto const runWhatIsThere = [&] {
        while (auto const item = shellExit ? std::nullopt : feed.next())
        {
            if (auto const* const notice = std::get_if<frontend::FeedNotice>(&*item))
            {
                messages.show(notice->message);
                continue;
            }
            auto const& text = std::get<frontend::FeedText>(*item).text;
            auto const result = lines.runLine(text);
            if (result.status == frontend::InputStatus::Incomplete)
                lines.refuseIncomplete(text);
            exitCode = result.status == frontend::InputStatus::Incomplete ? EXIT_FAILURE : result.exitCode;
            shellExit = result.shellExit;
        }
    };
    while (!shellExit)
    {
        auto line = commands::readSingleLine(services.standard.input, goOn);
        if (!line || line->empty())
            break;
        if (line->ends_with('\n'))
            line->pop_back();
        feed.add(*std::move(line));
        runWhatIsThere();
    }
    feed.end();
    runWhatIsThere();
    std::ignore = engine->leaveAll();
    std::ignore = host.flush();
    return shellExit.value_or(exitCode);
}

} // namespace endo::engine
