// SPDX-License-Identifier: Apache-2.0
#include <shell/ui/modules/GitModule.hpp>

#include <core/Environment.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <print>
#include <system_error>
#include <thread>

#include <platform/Process.hpp>

/// @file GitQueryAtExit.cpp
/// The threads that nobody waits for can run while the process ends. Here they do so for certain: behind the
/// destruction of all static objects that they could need. A Catch2 test cannot do that.

namespace
{

core::testing::ScopedTempDir* folder = nullptr;  ///< Has the program `git`. Belongs to main(), and is kept.
std::function<endo::GitInfo()>* query = nullptr; ///< What the thread of the prompt runs.
endo::platform::ProcessManager* processes = nullptr; ///< What the threads that wait for jobs use.

/// Runs after the destruction of everything static that was made after its registration.
void afterStatics()
{
    auto info = endo::GitInfo {};
    auto isWaiting = true;
    std::thread { [&] {
        info = (*query)();
        isWaiting = processes->wait(core::platform::InvalidProcessId).has_value();
    } }.join();
    auto ignored = std::error_code {};
    std::filesystem::remove_all(folder->path(), ignored);
    if (info.valid && info.branch == "at-exit" && !isWaiting)
        std::_Exit(EXIT_SUCCESS);
    std::println(stderr, "the branch is '{}' instead of 'at-exit'", info.branch);
    std::_Exit(EXIT_FAILURE);
}

} // namespace

int main()
{
    if (std::atexit(afterStatics) != 0)
        return EXIT_FAILURE;
    try
    {
        folder = std::make_unique<core::testing::ScopedTempDir>("endo_git_at_exit").release();
        auto const git = folder->path() / "git";
        std::ofstream { git } << "#!/bin/sh\necho '# branch.head at-exit'\n";
        std::filesystem::permissions(git, std::filesystem::perms::owner_all);
        if (!core::setProcessEnvironmentVariable("PATH", folder->path().string()))
            return EXIT_FAILURE;
        query = std::make_unique<std::function<endo::GitInfo()>>(
                    endo::gitStatusQuery("/", core::LiveEnvironment {}))
                    .release();
        processes = &endo::platform::PosixProcessManager::instance();
        // Now everything static is there that a query uses.
        if (auto const info = (*query)(); info.branch != "at-exit")
        {
            std::println(stderr, "before the exit, the branch is '{}'", info.branch);
            std::_Exit(EXIT_FAILURE);
        }
    }
    catch (std::exception const& error)
    {
        std::println(stderr, "{}", error.what());
        std::_Exit(EXIT_FAILURE);
    }
    return EXIT_SUCCESS; // afterStatics() decides
}
