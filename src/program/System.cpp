// SPDX-License-Identifier: Apache-2.0
#include <shell/UserVariable.hpp>

#include <http/HttpClient.hpp>

#include <core/Random.hpp>
#include <core/platform/Clock.hpp>
#include <core/tui/ClipboardWriter.hpp>
#include <core/tui/TerminalChannel.hpp>

#include <tuple>
#include <utility>

#include <commands/PipeSupport.hpp>
#include <platform/ProgramSearch.hpp>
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

System::System(Surroundings surroundings, std::shared_ptr<runtime::natives::Connections> connections):
    _surroundings { std::move(surroundings) },
    _processList { platform::createNativeProcessProvider() },
    _entries { runtime::natives::nativeEntryReader() },
    _control { runtime::natives::nativeProcessControl() },
    _connections { std::move(connections) },
    _library { {
        .variables = _surroundings.variables,
        .files = _surroundings.files,
        .directory = _surroundings.directory,
        .entries = _surroundings.entries != nullptr ? *_surroundings.entries : *_entries,
        .manager = _surroundings.processes,
        .provider = processList(),
        .control = _surroundings.control != nullptr ? *_surroundings.control : *_control,
        .downloader = _downloader,
        .server = _server,
        .connections = *_connections,
        .steady = core::platform::defaultSteadyClock(),
        .wall = core::platform::defaultSystemWallClock(),
        .pauser = _pauser,
        .random = core::systemRandom(),
        .conventions = _surroundings.conventions,
        .colors = _surroundings.colors,
        .arguments = _surroundings.arguments,
        .endoProgram = _surroundings.endoProgram,
        .streams = { .input = _surroundings.standard.input,
                     .output = _surroundings.standard.output,
                     .errors = _surroundings.standard.errors },
    } }
{
    // They stay in the surroundings, for createThreadSession().
    for (auto const& language: _surroundings.languages)
        std::ignore = _highlighters.registerLanguage(language);
}

std::expected<runtime::Session, std::string> System::createSession(runtime::Host& host,
                                                                   runtime::ValueDisplay* display,
                                                                   runtime::ShellProperties* properties,
                                                                   isoline::debug::Debugger* debugger)
{
    commands::ignoreClosedPipes();
    auto options = runtime::SessionOptions {};
    options.library = &_library;
    options.commands.emplace(services());
    options.display = display;
    options.properties = properties;
    options.debugger = debugger;
    return runtime::Session::create(options, host);
}

std::expected<runtime::ThreadSession, std::string> System::createThreadSession(runtime::Host& host) const
{
    auto surroundings = _surroundings;
    // It can ask the terminal, which must not happen twice at the same time.
    surroundings.terminal.sixel = {};
    auto system = std::make_shared<System>(std::move(surroundings), _connections);
    return system->createSession(host).transform([&](runtime::Session session) {
        return runtime::ThreadSession { .system = system, .session = std::move(session) };
    });
}

platform::ProcessProvider const& System::processList() const noexcept
{
    return _surroundings.processList != nullptr ? *_surroundings.processList : *_processList;
}

commands::Services System::services()
{
    auto rules = platform::nativeProgramRules();
    rules.known = _surroundings.conventions.knownPrograms;
    return {
        .files = _surroundings.files,
        .workingDirectory = _surroundings.directory,
        .environment = _surroundings.variables,
        .processes = _surroundings.processes,
        .processList = processList(),
        .system = platform::nativeSystemInformation(),
        .highlighters = _highlighters,
        .makeClipboard = _surroundings.makeClipboard,
        .patternStyle = _surroundings.conventions.pathStyle == runtime::natives::PathStyle::Windows
                            ? commands::PathStyle::Windows
                            : commands::PathStyle::Posix,
        .terminal = _surroundings.terminal,
        .endoProgram = _surroundings.endoProgram,
        .standard = _surroundings.standard,
        .programRules = rules,
        .takeInterrupt = {},
        .setUserVariable =
            [this](std::string_view name, std::string_view value) {
                writeUserVariable(_surroundings.standard.output, _surroundings.variables, name, value);
            },
        .programGroup = _surroundings.programGroup,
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
