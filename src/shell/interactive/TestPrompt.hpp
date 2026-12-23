// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/ShellIntegration.hpp>
#include <shell/TTY.hpp>
#include <shell/engine/ProcessHost.hpp>
#include <shell/interactive/PromptSession.hpp>

#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>
#include <core/platform/testing/TestWorkingDirectory.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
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

/// Gives this process another home as long as it exists. The history takes its file from there and not from
/// the variables of the session, and writes it after each line: without this, tests would replace that of the
/// user.
class ProcessHome
{
  public:
    /// @param home The home directory.
    explicit ProcessHome(std::filesystem::path const& home)
    {
        for (auto const* const name: { "HOME", "LOCALAPPDATA" })
        {
            auto const* const value = std::getenv(name);
            _before.emplace_back(name,
                                 value != nullptr ? std::optional<std::string> { value } : std::nullopt);
            set(name, home.string());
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

/// A session of the prompt, with real files and programs. There can only be one at a time.
class TestPrompt
{
  public:
    TestPrompt()
    {
        auto created = PromptSession::create({ .tty = tty,
                                               .variables = env,
                                               .workingDirectory = workingDirectory,
                                               .integration = integration,
                                               .places = {},
                                               .trustFolder = home / ".trust",
                                               .moduleFolders = {} });
        INFO((created ? std::string {} : created.error()));
        REQUIRE(created.has_value());
        session = *std::move(created);
        REQUIRE_FALSE(session->start().has_value());
    }

    /// Runs a line, or several that belong together. After `exit` the session can still be used.
    TestPrompt& operator()(std::string const& line)
    {
        // As the loop does before each line: hands over the size of the window and the settings.
        std::ignore = session->look();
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
    ProcessHome processHome { home.path() }; ///< Has to be there before the session.
    TestPTY tty;
    PromptVariables variables { home.path() };
    core::platform::testing::TestProcessEnvironment& env = variables.all;
    core::platform::testing::TestWorkingDirectory workingDirectory { home.path().generic_string() };
    ShellIntegration integration { tty, env, ShellIntegration::Identity {}, [] {
                                      return std::uint64_t { 1 };
                                  } };
    engine::InterruptCatcher catcher { engine::IgnoredInterrupt::IsCaught };
    engine::HangUpCatcher hangUpCatcher;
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

/// Which session the rows of a table run in.
enum class RowSessions : uint8_t
{
    Shared,   ///< All in one, as to start one takes long. Not for rows that change variables, the folder or
              ///< jobs.
    OnePerRow ///< Each in its own.
};

/// Runs the lines of a row and checks what comes of them. If that is wrong, the message has the name of the
/// row, and the test goes on.
inline void checkRow(TestPrompt& prompt, PromptRow const& row)
{
    INFO(row.name);
    for (auto const& line: row.lines)
        CHECK_NOTHROW(prompt(line));
    CHECK(prompt.take() == row.output);
    CHECK(prompt.exitCode == row.exitCode);
}

/// Checks all rows of a table. No row may depend on one before it.
inline void checkRows(std::span<PromptRow const> rows, RowSessions sessions = RowSessions::Shared)
{
    if (sessions == RowSessions::OnePerRow)
    {
        for (auto const& row: rows)
        {
            auto prompt = TestPrompt {};
            checkRow(prompt, row);
        }
        return;
    }
    auto prompt = TestPrompt {};
    for (auto const& row: rows)
        checkRow(prompt, row);
}

} // namespace endo::interactive::testing
