// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Clock.hpp>
#include <core/Random.hpp>
#include <core/platform/Clock.hpp>
#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>
#include <core/platform/testing/TestWorkingDirectory.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <platform/testing/MockProcessManager.hpp>
#include <platform/testing/MockProcessProvider.hpp>
#include <runtime/natives/Library.hpp>

/// A system that exists only in a test, for the native functions of a session.
namespace endo::runtime::testing
{

/// Describes every entry as a file of 1536 bytes, except those with the names `folder` and `link`.
class FakeEntryReader final: public natives::EntryReader
{
  public:
    [[nodiscard]] std::expected<natives::EntryStatus, std::error_code> read(
        std::filesystem::path const& path) const override
    {
        if (path.filename() == "folder")
            return natives::EntryStatus { .mode = 0755, .mtime = 1'700'000'000, .isDir = true };
        if (path.filename() == "link")
            return natives::EntryStatus {
                .mode = 0777, .mtime = 1'700'000'000, .isSymlink = true, .target = "file"
            };
        return natives::EntryStatus { .size = 1536, .mode = 0644, .mtime = 1'700'000'000 };
    }
};

/// Sends no signals.
class FakeProcessControl final: public natives::ProcessControl
{
  public:
    [[nodiscard]] int64_t ownProcess() const override { return 7; }

    [[nodiscard]] std::expected<void, std::string> send(int64_t /*process*/, int64_t /*signal*/) override
    {
        return {};
    }
};

/// Asks whether to stop, and otherwise downloads nothing.
class FakeDownloader final: public natives::Downloader
{
  public:
    [[nodiscard]] std::expected<int64_t, std::string> download(std::string const& /*url*/,
                                                               std::filesystem::path const& /*file*/,
                                                               natives::StopQuestion const& stop) override
    {
        return stop() ? std::unexpected { std::string { "aborted" } }
                      : std::expected<int64_t, std::string> { 404 };
    }
};

/// Answers the requests that a test lists, and then waits for Ctrl-C.
class FakeRequestServer final: public natives::RequestServer
{
  public:
    [[nodiscard]] std::expected<void, std::string> serve(uint16_t port,
                                                         natives::RequestHandler const& handler,
                                                         natives::StopQuestion const& stop) override
    {
        if (port == 1)
            return std::unexpected { std::string { "it is in use" } };
        for (auto const& path: requests)
        {
            auto body = handler(path);
            if (!body)
                return {};
            answers.push_back(*std::move(body));
        }
        while (!stop())
            ;
        return {};
    }

    std::vector<std::string> requests; ///< The paths that are requested.
    std::vector<std::string> answers;  ///< The bodies of the answers so far.
};

/// Lets the time of a clock pass.
class FakePauser final: public natives::Pauser
{
  public:
    explicit FakePauser(core::ManualClock& clock) noexcept: _clock { &clock } {}

    void pause(std::chrono::milliseconds duration) override { _clock->advance(duration); }

  private:
    core::ManualClock* _clock;
};

/// The system and the library that works with it. The working directory is `/w`.
struct TestLibrary
{
    core::platform::testing::TestProcessEnvironment variables;
    core::platform::testing::InMemoryFileSystem files;
    core::platform::testing::TestWorkingDirectory directory { "/w" };
    FakeEntryReader entries;
    platform::testing::MockProcessManager manager;
    platform::ProcessManager& programs = manager; ///< Starts the programs of `exec`.
    platform::testing::MockProcessProvider provider;
    FakeProcessControl control;
    FakeDownloader downloader;
    FakeRequestServer server;
    natives::NetConnections connections; ///< Opens no port unless a program does.
    core::ManualClock steady;
    core::platform::ManualWallClock wall;
    FakePauser pauser { steady };
    natives::Library library { { .variables = variables,
                                 .files = files,
                                 .directory = directory,
                                 .entries = entries,
                                 .manager = programs,
                                 .provider = provider,
                                 .control = control,
                                 .downloader = downloader,
                                 .server = server,
                                 .connections = connections,
                                 .steady = steady,
                                 .wall = wall,
                                 .pauser = pauser,
                                 .random = core::systemRandom(),
                                 .conventions = {},
                                 .arguments = { "first", "second" } } };

    /// Makes the program `/bin/tool`, which PATH finds, and the file `/w/file` with two lines.
    TestLibrary(): TestLibrary { nullptr } {}

    /// @param processes Starts the programs of `exec`; null for `manager`.
    explicit TestLibrary(platform::ProcessManager* processes):
        programs { processes != nullptr ? *processes : manager }
    {
        files.addDirectory("/w");
        files.setCurrentPath("/w");
        files.addFile("/w/file", "one\ntwo\n");
        files.addDirectory("/look");
        files.addFile("/look/folder", "");
        files.addFile("/look/link", "");
        files.addExecutable("/bin/tool");
        REQUIRE(variables.set("PATH", "/bin"));
    }

    TestLibrary(TestLibrary const&) = delete;
    TestLibrary(TestLibrary&&) = delete;
    TestLibrary& operator=(TestLibrary const&) = delete;
    TestLibrary& operator=(TestLibrary&&) = delete;
    ~TestLibrary() = default;
};

} // namespace endo::runtime::testing
