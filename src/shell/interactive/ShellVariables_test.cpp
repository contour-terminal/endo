// SPDX-License-Identifier: Apache-2.0
#include <shell/interactive/ShellVariables.hpp>

#include <core/platform/PathUtils.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <utility>

#include <platform/InstallPaths.hpp>

using namespace endo::interactive;
using core::platform::testing::TestProcessEnvironment;

TEST_CASE("ShellVariables.shell")
{
    // Programs such as `sudo -s` read SHELL and refuse a name without a path.
    auto variables = TestProcessEnvironment {};
    setShellVariables(variables, "/test");
    CHECK(variables.get("SHELL") == core::platform::normalizePath(endo::platform::executablePath().value()));
    CHECK(variables.get("PWD") == "/test");
}

TEST_CASE("ShellVariables.level")
{
    auto variables = TestProcessEnvironment {};
    setShellVariables(variables, "/test");
    CHECK(variables.get("ENDO_SHLVL") == "0");
    CHECK(shellLevelOf(variables) == 0);
    // A shell in a shell.
    setShellVariables(variables, "/test");
    CHECK(variables.get("ENDO_SHLVL") == "1");
    CHECK(shellLevelOf(variables) == 1);

    REQUIRE(variables.set("ENDO_SHLVL", "not_a_number"));
    setShellVariables(variables, "/test");
    CHECK(variables.get("ENDO_SHLVL") == "0");
}

TEST_CASE("ShellVariables.size")
{
    auto variables = TestProcessEnvironment {};
    for (auto const& [rows, columns]: { std::pair { 25, 80 }, std::pair { 40, 120 } })
    {
        auto size = endo::TerminalSize {};
        size.rows = static_cast<unsigned short>(rows);
        size.cols = static_cast<unsigned short>(columns);
        setTerminalSize(variables, size);
        CHECK(variables.get("LINES") == std::to_string(rows));
        CHECK(variables.get("COLUMNS") == std::to_string(columns));
    }
}
