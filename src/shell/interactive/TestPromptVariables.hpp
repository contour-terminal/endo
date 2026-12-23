// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/testing/TestProcessEnvironment.hpp>

#include <cstdlib>
#include <filesystem>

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
    return variables.setAndExport("HOME", home.generic_string()).has_value();
}

} // namespace endo::interactive::testing
