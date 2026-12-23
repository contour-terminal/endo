// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/testing/TestProcessEnvironment.hpp>

#include <array>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

/// @file TestPromptVariables.hpp
/// The variables of a prompt for tests, for the unit tests (TestPrompt.hpp) and for endo-test.

namespace endo::interactive::testing
{

/// Sets variables that find the real programs, and a home.
/// @param variables Where to set them.
/// @param home The home directory.
/// @return Whether all of them could be set.
[[nodiscard]] inline bool setPromptVariables(core::platform::testing::TestProcessEnvironment& variables,
                                             std::filesystem::path const& home)
{
    for (auto const* const name: { "PATH", "PATHEXT", "SystemRoot" })
        if (auto const* const value = std::getenv(name))
            if (!variables.setAndExport(name, value))
                return false;
#if defined(_WIN32)
    // Has the history, which would be in the current folder without it.
    if (!variables.setAndExport("LOCALAPPDATA", home.string()))
        return false;
#endif
    return variables.setAndExport("HOME", home.generic_string()).has_value();
}

/// Gives this process another home as long as it exists. A session takes the file of its history from its own
/// variables, but whatever asks the process instead must not find the files of the user either: a history
/// that a test has replaced cannot be brought back.
class ProcessHome
{
  public:
    /// @param home The home directory.
    explicit ProcessHome(std::filesystem::path const& home)
    {
        for (auto const& [name, isHome]: Variables)
        {
            auto const* const value = std::getenv(name);
            _before.emplace_back(name,
                                 value != nullptr ? std::optional<std::string> { value } : std::nullopt);
            set(name, isHome ? std::optional { home.string() } : std::nullopt);
        }
    }

    ~ProcessHome()
    {
        for (auto const& [name, value]: _before)
            set(name, value);
    }

    ProcessHome(ProcessHome const&) = delete;
    ProcessHome(ProcessHome&&) = delete;
    ProcessHome& operator=(ProcessHome const&) = delete;
    ProcessHome& operator=(ProcessHome&&) = delete;

  private:
    /// A variable that says where files of the user are.
    struct Variable
    {
        char const* name;
        bool isHome; ///< Whether it names the home; otherwise it is unset.
    };

    static constexpr auto Variables = std::to_array<Variable>({
        { .name = "HOME", .isHome = true },
        { .name = "LOCALAPPDATA", .isHome = true },
        { .name = "HISTFILE", .isHome = false },
        { .name = "XDG_STATE_HOME", .isHome = false },
    });

    /// @param value Its value; nothing to unset it.
    static void set(char const* name, std::optional<std::string> const& value)
    {
#if defined(_WIN32)
        // An empty value unsets it.
        _putenv_s(name, value.value_or("").c_str());
#else
        if (value)
            ::setenv(name, value->c_str(), 1);
        else
            ::unsetenv(name);
#endif
    }

    std::vector<std::pair<char const*, std::optional<std::string>>> _before;
};

} // namespace endo::interactive::testing
