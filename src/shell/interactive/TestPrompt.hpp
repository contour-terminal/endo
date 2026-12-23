// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/TTY.hpp>
#include <shell/engine/ProcessHost.hpp>
#include <shell/interactive/PromptSession.hpp>

#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>
#include <core/platform/testing/TestWorkingDirectory.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/// @file TestPrompt.hpp
/// A prompt for tests: runs lines on the engine, on a terminal of its own.

namespace endo::interactive::testing
{

/// Variables that find the real programs, and a home that is empty.
class PromptVariables
{
  public:
    /// @param home The home directory.
    explicit PromptVariables(std::filesystem::path const& home)
    {
        for (auto const* const name: { "PATH", "PATHEXT", "SystemRoot" })
            if (auto const* const value = std::getenv(name))
                REQUIRE(all.setAndExport(name, value));
        REQUIRE(all.setAndExport("HOME", home.generic_string()));
    }

    core::platform::testing::TestProcessEnvironment all;
};

/// A session of the prompt, with real files and programs. There can only be one at a time.
class TestPrompt
{
  public:
    TestPrompt()
    {
        auto created =
            PromptSession::create({ .tty = tty, .variables = env, .workingDirectory = workingDirectory });
        INFO((created ? std::string {} : created.error()));
        REQUIRE(created.has_value());
        session = *std::move(created);
        REQUIRE_FALSE(session->start().has_value());
    }

    /// Runs a line, or several that belong together. After `exit` the session can still be used.
    TestPrompt& operator()(std::string const& line)
    {
        last = session->run(line);
        exitCode = last.outcome.status;
        return *this;
    }

    /// @return All that was written to the terminal so far, also as errors.
    [[nodiscard]] std::string output() const { return tty.output(); }

    /// @return What was written since the last time.
    [[nodiscard]] std::string take()
    {
        auto const all = tty.output();
        return all.substr(std::exchange(_taken, all.size()));
    }

    /// Writes a file.
    /// @param name Its name in the home directory, which is also the working directory.
    /// @return Its path.
    std::filesystem::path write(std::string_view name, std::string_view text) const
    {
        auto const path = home / name;
        std::ofstream { path, std::ios::binary } << text;
        return path;
    }

    core::testing::ScopedTempDir home { "endo_prompt" };
    TestPTY tty;
    PromptVariables variables { home.path() };
    core::platform::testing::TestProcessEnvironment& env = variables.all;
    core::platform::testing::TestWorkingDirectory workingDirectory { home.path().generic_string() };
    engine::InterruptCatcher catcher { engine::IgnoredInterrupt::IsCaught };
    std::unique_ptr<PromptSession> session; ///< Never null.
    LineResult last;                        ///< What became of the last line.
    int exitCode = -1;                      ///< Of the last line.

  private:
    std::size_t _taken = 0;
};

/// Lines that belong together, and what comes of them.
struct PromptRow
{
    std::string_view name;          ///< For messages: the case of today's shell that it comes from.
    std::vector<std::string> lines; ///< They run one after the other.
    std::string_view output;        ///< What all of them write.
    int exitCode = 0;               ///< Of the last line.
};

/// Runs rows in one session, as to start one takes long. So a row must not depend on what is not defined.
inline void checkRows(std::span<PromptRow const> rows)
{
    auto prompt = TestPrompt {};
    for (auto const& [name, lines, output, exitCode]: rows)
    {
        INFO(name);
        for (auto const& line: lines)
            prompt(line);
        CHECK(prompt.take() == output);
        CHECK(prompt.exitCode == exitCode);
    }
}

} // namespace endo::interactive::testing
