// SPDX-License-Identifier: Apache-2.0
#include <http/HttpClient.hpp>

#include <core/Random.hpp>
#include <core/platform/Clock.hpp>
#include <core/platform/FileSystem.hpp>
#include <core/platform/NativeFileSystem.hpp>
#include <core/tui/ClipboardWriter.hpp>
#include <core/tui/TerminalChannel.hpp>

#include <tuple>
#include <utility>

#include <commands/PipeSupport.hpp>
#include <platform/SystemInformation.hpp>
#include <program/System.hpp>

namespace endo::program
{

platform::ProcessManager& nativeProcesses()
{
#if defined(_WIN32)
    return platform::WindowsProcessManager::instance();
#else
    return platform::PosixProcessManager::instance();
#endif
}

System::System(Surroundings surroundings):
    _surroundings { std::move(surroundings) },
    _processList { platform::createNativeProcessProvider() },
    _entries { runtime::natives::nativeEntryReader() },
    _control { runtime::natives::nativeProcessControl() },
    _library { {
        .variables = _surroundings.variables,
        .files = core::platform::NativeFileSystem::instance(),
        .directory = _surroundings.directory,
        .entries = *_entries,
        .manager = nativeProcesses(),
        .provider = *_processList,
        .control = *_control,
        .downloader = _downloader,
        .server = _server,
        .steady = core::platform::defaultSteadyClock(),
        .wall = core::platform::defaultSystemWallClock(),
        .pauser = _pauser,
        .random = core::systemRandom(),
        .conventions = runtime::natives::nativeSystemConventions(),
        .colors = _surroundings.colors,
        .arguments = _surroundings.arguments,
    } }
{
    for (auto& language: _surroundings.languages)
        std::ignore = _highlighters.registerLanguage(std::move(language));
}

std::expected<runtime::Session, std::string> System::createSession(runtime::Host& host)
{
    commands::ignoreClosedPipes();
    auto options = runtime::SessionOptions {};
    options.library = &_library;
    options.commands.emplace(services());
    return runtime::Session::create(options, host);
}

commands::Services System::services()
{
    return {
        .files = core::platform::NativeFileSystem::instance(),
        .workingDirectory = _surroundings.directory,
        .environment = _surroundings.variables,
        .processes = nativeProcesses(),
        .processList = *_processList,
        .system = platform::nativeSystemInformation(),
        .highlighters = _highlighters,
        .makeClipboard =
            [] {
                return core::tui::ClipboardWriter { core::tui::openControllingTerminal,
                                                    core::platform::defaultSteadyClock() };
            },
        .terminal = _surroundings.terminal,
        .endoProgram = _surroundings.endoProgram,
        .standard = _surroundings.standard,
        .takeInterrupt = {},
    };
}

std::expected<int64_t, std::string> System::Downloader::download(std::string const& url,
                                                                 std::filesystem::path const& file,
                                                                 runtime::natives::StopQuestion const& stop)
{
    auto const client = http::HttpClient {};
    return runtime::natives::HttpDownloader { client }.download(url, file, stop);
}

} // namespace endo::program
