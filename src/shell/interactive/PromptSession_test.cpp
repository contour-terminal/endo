// SPDX-License-Identifier: Apache-2.0
#include <shell/ShellIntegration.hpp>
#include <shell/TTY.hpp>
#include <shell/history/PersistentHistory.hpp>
#include <shell/interactive/PromptSession.hpp>

#include <core/platform/WorkingDirectory.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace endo;
using namespace endo::interactive;

TEST_CASE("PromptSession.history_is_that_of_its_variables")
{
    // A session must know the entries before it can write the file, which it does as a whole. And one with a
    // home of its own must not touch that of whoever runs it.
    auto const home = core::testing::ScopedTempDir { "endo_session" };
    auto variables = core::platform::testing::TestProcessEnvironment {};
    for (auto const* const name: { "HOME", "LOCALAPPDATA", "XDG_CONFIG_HOME" })
        REQUIRE(variables.set(name, home.path().generic_string()));
    auto const file = PersistentHistory::defaultHistoryPath(variables);
    CHECK(file.generic_string().starts_with(home.path().generic_string()));
    std::filesystem::create_directories(file.parent_path());
    std::ofstream { file } << "version: 2\nentries:\n  - cmd: earlier\n    ts: 1700000000\n    count: 1\n";

    auto terminal = TestPTY {};
    auto const directory = core::platform::nativeWorkingDirectory();
    auto integration = ShellIntegration { terminal, variables, {}, [] { return 1; } };
    auto const session = PromptSession::create({ .tty = terminal,
                                                 .variables = variables,
                                                 .workingDirectory = *directory,
                                                 .integration = integration,
                                                 .places = {},
                                                 .trustFolder = home / "trust",
                                                 .moduleFolders = {} });
    REQUIRE(session);
    CHECK((*session)->history().entries() == std::vector<std::string> { "earlier" });

    CHECK((*session)->run("let x = 1").outcome.status == 0);
    auto const written =
        std::string { std::istreambuf_iterator<char> { std::ifstream { file }.rdbuf() }, {} };
    CHECK(written.contains("earlier"));
    CHECK(written.contains("let x = 1"));
}
