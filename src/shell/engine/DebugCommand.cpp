// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/DebugCommand.hpp>

#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/WorkingDirectory.hpp>

#include <cstdlib>
#include <print>
#include <utility>

#include <commands/Pipeline.hpp>
#include <dap/DapServer.hpp>
#include <dap/ProtocolStreams.hpp>
#include <debugger/DebuggedProgram.hpp>
#include <platform/InstallPaths.hpp>

namespace endo::engine
{

int runDebugAdapter(std::vector<std::filesystem::path> moduleFolders)
{
    // An editor that goes away without a word is no reason to end before the program has.
    commands::ignoreClosedPipes();
    auto const streams = dap::ProtocolStreams::take();
    if (!streams)
    {
        std::println(stderr, "endo: {}", streams.error());
        return EXIT_FAILURE;
    }
    auto const variables = core::platform::nativeProcessEnvironment();
    auto const directory = core::platform::nativeWorkingDirectory();
    auto const files = core::platform::NativeFileSystem {};
    auto launcher = debugger::DebugLauncher { {
        .variables = *variables,
        .directory = *directory,
        .files = files,
        .endoProgram = platform::executablePath().value_or("endo"),
    } };
    dap::DapServer { (*streams)->input(), (*streams)->output(), launcher, std::move(moduleFolders) }.run();
    return EXIT_SUCCESS;
}

} // namespace endo::engine
