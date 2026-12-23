// SPDX-License-Identifier: Apache-2.0
#include <shell/CompileCommand.hpp>
#include <shell/SixelCapability.hpp>
#include <shell/TTY.hpp>
#include <shell/engine/Engine.hpp>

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
#include <iterator>
#include <print>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <codegen/CompiledModule.hpp>
#include <codegen/Compiler.hpp>
#include <frontend/Diagnostic.hpp>
#include <frontend/check/Modules.hpp>
#include <platform/InstallPaths.hpp>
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

    /// Lets a program use the standard streams of this process.
    class ProcessHost final: public runtime::Host
    {
      public:
        void write(runtime::Stream stream, std::string_view text) noexcept override
        {
            auto* const file = stream == runtime::Stream::Output ? stdout : stderr;
            std::fwrite(text.data(), 1, text.size(), file);
        }

        void flush() noexcept override
        {
            std::fflush(stdout);
            std::fflush(stderr);
        }

        /// Never reports a press: nothing catches Ctrl-C yet, so it ends the process at once.
        [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override { return runtime::CtrlC::NotPressed; }
    };

#if defined(_WIN32)
    using NativeTTY = WindowsTTY;
#else
    using NativeTTY = RealTTY;
#endif

    /// The surroundings of a program that has the terminal of endo.
    /// @param tty The terminal.
    /// @param sixel Knows whether it shows pictures; must outlive the program.
    [[nodiscard]] program::System::Surroundings surroundingsOf(TTY& tty,
                                                               SixelCapabilityProvider& sixel,
                                                               core::platform::ProcessEnvironment& variables,
                                                               core::platform::WorkingDirectory& directory)
    {
        auto const size = tty.getSize().value_or(TerminalSize {});
        return {
            .variables = variables,
            .directory = directory,
            .terminal = { .columns = size.cols,
                          .rows = size.rows,
                          .widthInPixels = size.xpixel,
                          .heightInPixels = size.ypixel,
                          .inputIsTerminal = tty.isTerminal(),
                          .hyperlinks = true,
                          .sixel = [&sixel] { return sixel.supportsSixel(); } },
            .standard = { .input = tty.inputFd(), .output = tty.outputFd(), .errors = tty.errorFd() },
            .endoProgram = platform::executablePath().value_or("endo"),
            .colors = core::platform::isTerminal(tty.outputFd()) ? runtime::natives::Colors::Yes
                                                                 : runtime::natives::Colors::No,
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

int runFile(std::string_view path)
{
    auto program = path.ends_with(TreeExtension) ? compileTree(path) : compileSource(path);
    if (!program)
    {
        print(program.error());
        return EXIT_FAILURE;
    }
    print(linesOf(program->warnings));

    auto& tty = NativeTTY::instance();
    auto const variables = core::platform::nativeProcessEnvironment();
    auto const directory = core::platform::nativeWorkingDirectory();
    auto sixel = TerminalSixelCapability { tty, *variables };
    auto system = program::System { surroundingsOf(tty, sixel, *variables, *directory) };
    auto host = ProcessHost {};
    auto const ending = system.createSession(host).and_then(
        [&](runtime::Session session) { return program::run(session, *std::move(program)); });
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

} // namespace endo::engine
