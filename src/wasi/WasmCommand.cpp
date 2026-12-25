// SPDX-License-Identifier: Apache-2.0
#include <core/Random.hpp>
#include <core/Utf8Path.hpp>
#include <core/async/Task.hpp>
#include <core/fs/NativeFileSystem.hpp>
#include <core/platform/Clock.hpp>

#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <iostream>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/cli/FaultHandlerProvider.hpp>
#include <isoline/cli/FileAccess.hpp>
#include <isoline/cli/ToolEnvironment.hpp>
#include <isoline/cli/ToolRuntime.hpp>
#include <isoline/cli/UserDirectories.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/PageSizeProbe.hpp>
#include <isoline/platform/AlternateStack.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/text/TextLimits.hpp>
#include <platform/WasmProgram.hpp>
#include <wasi/Advice.hpp>
#include <wasi/CommandLine.hpp>
#include <wasi/WasmCommand.hpp>

namespace endo::wasi
{

namespace
{
    using isoline::cli::ExitCode;
    using isoline::cli::FileError;
    using isoline::cli::VerbArguments;
    using isoline::cli::VerbOption;

    /// What Isoline calls the list of functions that the program has called. No file: see ProgramFiles.
    constexpr auto CallsName = std::string_view { "calls" };

    /// The files of one run: the program is read, and the only thing written is the list of its calls, which
    /// stays in memory. So Isoline writes no file here, whatever it is asked to.
    class ProgramFiles final: public isoline::cli::IFileAccess
    {
      public:
        /// @param files Reads the program; must outlive this object.
        explicit ProgramFiles(isoline::cli::IFileAccess& files) noexcept: _files { files } {}

        [[nodiscard]] core::async::Task<std::expected<std::vector<std::byte>, FileError>> read(
            std::string path, std::size_t maxBytes) override
        {
            return _files.read(std::move(path), maxBytes);
        }

        [[nodiscard]] std::expected<void, FileError> write(std::string_view /*path*/,
                                                           std::span<std::byte const> bytes) override
        {
            _calls.assign(reinterpret_cast<char const*>(bytes.data()), bytes.size());
            return {};
        }

        [[nodiscard]] bool isTerminal(std::string_view /*path*/) const override { return false; }

        [[nodiscard]] bool isSameFile(std::string_view /*first*/, std::string_view /*second*/) const override
        {
            return false;
        }

        /// @return The functions that the program has called, once it has ended.
        [[nodiscard]] std::string const& calls() const noexcept { return _calls; }

      private:
        isoline::cli::IFileAccess& _files;
        std::string _calls;
    };

    void report(Surroundings const& surroundings, std::string_view message)
    {
        surroundings.errors << "endo: " << message << '\n';
    }

    [[nodiscard]] int refuse(Surroundings const& surroundings, ExitCode code, std::string_view message)
    {
        report(surroundings, message);
        return static_cast<int>(code);
    }

    /// Reads a program again to find out for what it was made.
    /// @return As unsupportedWasi().
    [[nodiscard]] std::optional<std::string_view> versionOf(Surroundings const& surroundings,
                                                            std::string_view name)
    {
        auto const path = core::pathFromUtf8(name);
        if (!path)
            return std::nullopt;
        auto const program = surroundings.files.readFile(*path);
        return program ? unsupportedWasi(std::as_bytes(std::span { *program })) : std::nullopt;
    }

    /// Says what is known about a run that has not ended well.
    /// @param arguments What ran.
    /// @param code How it ended.
    /// @param calls The functions that the program has called.
    /// @param messages What Isoline says. If that is nothing, the exit code is the one of the program.
    void explain(Surroundings const& surroundings,
                 VerbArguments const& arguments,
                 ExitCode code,
                 std::string_view calls,
                 std::string_view messages)
    {
        if (code == ExitCode::InputRefused && !messages.empty())
            if (auto const version = versionOf(surroundings, arguments.input))
            {
                report(surroundings,
                       std::format("cannot run '{}': it is made for {}, and endo has WASI 0.3 only",
                                   arguments.input,
                                   *version));
                return;
            }
        surroundings.errors << messages;
        if (code == ExitCode::Success)
            return;
        for (auto const& advice: missingGrants(arguments, calls))
            report(surroundings, advice);
    }

    /// Runs a program with everything the system has, as the `main` of Isoline's own tool does.
    [[nodiscard]] int runFile(VerbArguments arguments, Surroundings const& surroundings)
    {
        // Endo must not keep compiled code on disk, see cmake/EndoThirdParties.cmake.
        arguments.options[static_cast<std::size_t>(VerbOption::NoCache)] = "";
        arguments.options[static_cast<std::size_t>(VerbOption::WasiCallLog)] = CallsName;

        // First, so that it goes last: closing files is work for it.
        auto runtime = isoline::cli::ToolRuntime {};
        auto const clock = core::platform::SystemWallClock {};
        auto descriptors = core::fs::makeNativeDescriptorFileSystem(
            runtime.home(), runtime.blocking(), clock, core::systemRandom());
        if (!descriptors)
            return refuse(surroundings,
                          ExitCode::ToolFailure,
                          std::format("cannot reach the files: {}", descriptors.error().toString()));
        auto const cpu = isoline::execution::HostCpuFeatureProbe {};
        auto const pageSize = isoline::execution::HostPageSizeProbe {};
        auto faultHandlers =
            isoline::cli::FaultHandlerProvider { isoline::execution::FaultHandlerConfig {},
                                                 isoline::platform::systemFaultInterception() };
        auto tool = isoline::cli::ToolEnvironment {
            .fileSystem = **descriptors,
            .random = core::systemRandom(),
            .clock = clock,
            .cpuProbe = cpu,
            .pageSizeProbe = pageSize,
            .faultHandlers = faultHandlers,
            .alternateStack = isoline::platform::makeSystemAlternateStack(),
            .directories = isoline::cli::userDirectories(surroundings.environment),
            .workingDirectory = std::nullopt, // Only for a cache.
            .loop = &runtime.loop(),
            .processEnvironment = &surroundings.environment,
            .platformFileSystem = &surroundings.files,
        };
        auto systemFiles = isoline::cli::SystemFileAccess {
            surroundings.files,
            **descriptors,
            { .input = std::cin, .output = std::cout, .outputDevice = isoline::cli::OutputDevice::Other },
            std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
        };
        auto files = ProgramFiles { systemFiles };
        auto messages = std::ostringstream {};
        auto const context = isoline::cli::VerbContext { .files = files,
                                                         .output = surroundings.output,
                                                         .diagnostics = messages,
                                                         .environment = tool,
                                                         .limits = {} };
        auto const code = runtime.run(isoline::cli::runVerb(context, arguments));
        explain(surroundings, arguments, code, files.calls(), messages.view());
        return static_cast<int>(code);
    }

    /// Runs a file if it is one that can be run.
    [[nodiscard]] int checkAndRunFile(VerbArguments arguments, Surroundings const& surroundings)
    {
        auto const& name = arguments.input;
        auto const path = core::pathFromUtf8(name);
        if (!path || !surroundings.files.exists(*path))
            return refuse(surroundings, ExitCode::InputNotFound, std::format("there is no file '{}'", name));
        // Isoline would also take text and its own compiled files.
        if (!platform::isWebAssembly(surroundings.files, *path))
            return refuse(
                surroundings,
                ExitCode::InputRefused,
                std::format("cannot run '{}': it is not a WebAssembly file, or cannot be read", name));
        return runFile(std::move(arguments), surroundings);
    }
} // namespace

int runWasmCommand(std::span<char const* const> words, Surroundings const& surroundings)
{
    auto request = parseCommandLine(words);
    if (!request)
        return refuse(surroundings,
                      ExitCode::ToolFailure,
                      std::format("wasm: {}\nTry 'endo wasm --help' for more information.", request.error()));
    auto* const run = std::get_if<RunFile>(&*request);
    if (run == nullptr)
    {
        surroundings.output << helpText();
        return static_cast<int>(ExitCode::Success);
    }
    try
    {
        return checkAndRunFile(std::move(run->arguments), surroundings);
    }
    catch (...)
    {
        // The system can lack memory or threads. Without this, it would look as if the program had failed.
        auto const failure = isoline::cli::failureOfCurrentException("endo");
        surroundings.errors << failure.message << '\n';
        return static_cast<int>(isoline::cli::exitCodeOf(failure.refusal));
    }
}

} // namespace endo::wasi
