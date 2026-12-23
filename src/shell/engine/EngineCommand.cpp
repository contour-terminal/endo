// SPDX-License-Identifier: Apache-2.0
#include <shell/CompileCommand.hpp>
#include <shell/SixelCapability.hpp>
#include <shell/TTY.hpp>
#include <shell/engine/CommandsWithoutShell.hpp>
#include <shell/engine/Engine.hpp>
#include <shell/engine/EngineCommand.hpp>
#include <shell/engine/ProcessHost.hpp>
#include <shell/engine/PromptLines.hpp>
#include <shell/engine/SourceRequests.hpp>
#include <shell/engine/TerminalDisplay.hpp>
#include <shell/engine/TerminalSurroundings.hpp>
#include <shell/output/MistakeFormatter.hpp>
#include <shell/output/TableOutput.hpp>
#include <shell/ui/SyntaxHighlighter.hpp>

#include <core/platform/FileSystem.hpp>
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/WorkingDirectory.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <iterator>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <codegen/CompiledModule.hpp>
#include <codegen/Compiler.hpp>
#include <commands/Jobs.hpp>
#include <commands/Pipeline.hpp>
#include <commands/Reader.hpp>
#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/prompt/Prompt.hpp>
#include <program/EmbeddedLibrary.hpp>
#include <program/Program.hpp>
#include <program/System.hpp>
#include <runtime/Host.hpp>
#include <runtime/Session.hpp>
#include <typedtree/Text.hpp>

namespace endo::engine
{

namespace
{

    /// What the names of files with a typed tree end with. Every other file has source.
    constexpr auto TreeExtension = std::string_view { ".tree" };

#if defined(_WIN32)
    using NativeTTY = WindowsTTY;
#else
    using NativeTTY = RealTTY;
#endif

    /// What shows the values of a program. Nothing can change the settings of listings yet, since the
    /// properties of the shell are missing.
    TerminalDisplay displayOf(TTY const& tty, core::tui::SyntaxHighlighterRegistry const& highlighters)
    {
        return TerminalDisplay { tty, highlighters, [] { return ListingSettings {}; } };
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
        return program::link(std::move(modules), program::EmbeddedLibrary::instance())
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
        return program::compile(path, *std::move(source), modules, program::EmbeddedLibrary::instance())
            .transform_error(
                [](program::Rejection const& rejection) { return linesOf(rejection.diagnostics); });
    }

    /// The host of a session that runs no program.
    class SilentHost final: public runtime::Host
    {
      public:
        [[nodiscard]] platform::WriteResult write(runtime::Stream /*stream*/,
                                                  std::string_view /*text*/) noexcept override
        {
            return platform::WriteResult::Complete;
        }

        [[nodiscard]] platform::WriteResult flush() noexcept override
        {
            return platform::WriteResult::Complete;
        }

        [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override { return runtime::CtrlC::NotPressed; }
    };
} // namespace

std::string describeEngine()
{
    auto host = SilentHost {};
    auto const session = runtime::Session::create(runtime::SessionOptions {}, host);
    auto const how = [&] -> std::string {
        if (!session)
            return std::format("unavailable: {}", session.error());
        if (session->engine() == runtime::EngineKind::Compiled)
            return "compiled";
        return std::format("interpreted: {}", session->interpretedBecause());
    }();
    return std::format("Engine: Isoline {}, {}", ENDO_ISOLINE_COMMIT, how);
}

int runFile(TTY& tty, std::string_view path, std::span<char const* const> arguments)
{
    auto program = path.ends_with(TreeExtension) ? compileTree(path) : compileSource(path);
    if (!program)
    {
        print(program.error());
        return EXIT_FAILURE;
    }
    print(linesOf(program->warnings));

    auto const variables = core::platform::nativeProcessEnvironment();
    auto const directory = core::platform::nativeWorkingDirectory();
    auto sixel = TerminalSixelCapability { tty, *variables };
    auto surroundings = surroundingsOf(tty, sixel, *variables, *directory, arguments);
    auto host = ProcessHost { surroundings.standard };
    auto system = program::System { std::move(surroundings) };
    auto display = displayOf(tty, system.highlighters());
    auto const ending = system.createSession(host, &display).and_then([&](runtime::Session session) {
        auto const catcher = InterruptCatcher { IgnoredInterrupt::StaysIgnored };
        return program::run(session, *std::move(program));
    });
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

int runLines(TTY& tty)
{
    auto const variables = core::platform::nativeProcessEnvironment();
    auto const directory = core::platform::nativeWorkingDirectory();
    auto sixel = TerminalSixelCapability { tty, *variables };
    auto system = program::System { surroundingsOf(tty, sixel, *variables, *directory, {}) };
    auto services = system.services();
    auto const catcher = InterruptCatcher { IgnoredInterrupt::StaysIgnored };
    services.noteInterrupt = &notePress;
    auto host = ProcessHost { services.standard };
    // Without a terminal of their own: `&` works, Ctrl-Z does not.
    auto jobs = commands::Jobs { services.processes, nullptr };
    services.jobs = &jobs;
    auto requests = SourceRequests { services.files, services.workingDirectory };
    auto shell = CommandsWithoutShell { requests };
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
    auto lines = PromptLines { *engine, *trees, services.workingDirectory, messages, requests };

    // Read without a buffer: what follows a line belongs to the commands in it.
    return lines.runInput(
        [&] { return commands::readSingleLine(services.standard.input, [] { return false; }); }, host);
}

int runFile(std::string_view path, std::span<char const* const> arguments)
{
    return runFile(NativeTTY::instance(), path, arguments);
}

int runLines()
{
    return runLines(NativeTTY::instance());
}

} // namespace endo::engine
