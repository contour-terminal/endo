// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Clock.hpp>
#include <core/Random.hpp>
#include <core/platform/Clock.hpp>
#include <core/platform/FileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/WorkingDirectory.hpp>

#include <filesystem>
#include <string>
#include <vector>

#include <platform/Process.hpp>
#include <platform/ProcessProvider.hpp>
#include <runtime/natives/Clock.hpp>
#include <runtime/natives/Connections.hpp>
#include <runtime/natives/Environment.hpp>
#include <runtime/natives/Fetch.hpp>
#include <runtime/natives/Files.hpp>
#include <runtime/natives/Markdown.hpp>
#include <runtime/natives/Paths.hpp>
#include <runtime/natives/Processes.hpp>
#include <runtime/natives/RequestServer.hpp>
#include <runtime/natives/System.hpp>

namespace endo::runtime::natives
{

/// The native functions that work with the system, for the programs of a session.
class Library
{
  public:
    /// The system. All of it must outlive the library.
    struct Dependencies
    {
        core::platform::ProcessEnvironment& variables;     ///< The environment variables.
        core::platform::FileSystem const& files;           ///< Files and directories.
        core::platform::WorkingDirectory const& directory; ///< Where relative paths start.
        EntryReader const& entries;                        ///< Describes the entries of directories.
        platform::ProcessManager& manager;                 ///< Starts programs.
        platform::ProcessProvider const& provider;         ///< Knows what runs.
        ProcessControl& control;                           ///< Sends signals.
        Downloader& downloader;                            ///< Gets files from the network.
        RequestServer& server;                             ///< Serves HTTP.
        Connections& connections;                          ///< Serves HTTP on several threads.
        core::IClock const& steady;                        ///< Measures time.
        core::platform::WallClockRef wall;                 ///< Tells the time.
        Pauser& pauser;                                    ///< Lets time pass.
        core::IRandom& random;                             ///< Where random numbers start.
        SystemConventions conventions;                     ///< What the system does its own way.
        Colors colors = Colors::No;                        ///< Whether to print with colors.
        std::vector<std::string> arguments;                ///< What the script was started with.
        std::filesystem::path endoProgram = "endo";        ///< Runs WebAssembly files.
        StandardStreams streams = {};                      ///< What the programs of `exec` read and write.
    };

    /// @param dependencies The system.
    explicit Library(Dependencies const& dependencies);

    Library(Library const&) = delete;
    Library(Library&&) = delete;
    Library& operator=(Library const&) = delete;
    Library& operator=(Library&&) = delete;
    ~Library() = default;

    PathStyle pathStyle;                ///< How paths are written.
    Colors colors;                      ///< Whether to print with colors.
    std::vector<std::string> arguments; ///< `args`.
    RandomNumbers random;               ///< `rand`.
    Environment environment;            ///< `env`, `Env.set`, `which` and `Path.temporary_directory`.
    Files files;                        ///< `ls` and `File`.
    Processes processes;                ///< `exec`, `ps` and `Process`.
    Fetcher fetcher;                    ///< `fetch`.
    Clock clock;                        ///< `sleep`, `time` and `DateTime.now`.
    RequestServer& server;              ///< `httpServe`.
    Connections& connections;           ///< `Server` and `Connection`.
};

} // namespace endo::runtime::natives
