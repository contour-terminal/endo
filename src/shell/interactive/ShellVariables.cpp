// SPDX-License-Identifier: Apache-2.0
#include <shell/interactive/ShellVariables.hpp>

#include <core/platform/PathUtils.hpp>

#include <charconv>
#include <string>
#include <system_error>
#include <tuple>

#include <platform/InstallPaths.hpp>

namespace endo::interactive
{

namespace
{
    constexpr auto LevelName = "ENDO_SHLVL";
} // namespace

// Setting fails only for names and values that cannot be in an environment, which none of these is.

void setShellVariables(core::platform::ProcessEnvironment& variables,
                       std::filesystem::path const& directory,
                       SystemHome home)
{
    if (home == SystemHome::InUserProfile && variables.get("HOME").value_or("").empty())
        if (auto const profile = variables.get("USERPROFILE"); profile && !profile->empty())
            std::ignore = variables.setAndExport("HOME", *profile);
    // Programs such as sudo refuse a name without a path.
    auto const program = platform::executablePath();
    std::ignore = variables.setAndExport(
        "SHELL", program ? core::platform::normalizePath(*program) : std::string { "endo" });
    std::ignore = variables.set("PWD", core::platform::normalizePath(directory));
    auto const level = variables.get(LevelName) ? shellLevelOf(variables) + 1 : 0;
    std::ignore = variables.setAndExport(LevelName, std::to_string(level));
}

void setTerminalSize(core::platform::ProcessEnvironment& variables, TerminalSize const& size)
{
    std::ignore = variables.set("LINES", std::to_string(size.rows));
    std::ignore = variables.set("COLUMNS", std::to_string(size.cols));
}

int shellLevelOf(core::Environment const& variables)
{
    auto const text = variables.get(LevelName).value_or("");
    auto level = 0;
    auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), level);
    // One that is no number counts as in front of the outermost shell.
    return error == std::errc {} ? level : -1;
}

} // namespace endo::interactive
