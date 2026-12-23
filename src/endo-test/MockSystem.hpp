// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#include <platform/testing/MockProcessProvider.hpp>
#include <runtime/natives/System.hpp>

namespace endo::test
{

/// The files and processes that a test with `# mock-system: structured` sees instead of those of this
/// computer: the same as in the mode `structured`, whose tests state their names, sizes and so on. Files that
/// a program writes are only in memory.
class MockSystem
{
  public:
    /// The folder with the three entries: where a program starts, and also the home directory of the user.
    static constexpr auto Folder = std::string_view { "/tmp" };

    MockSystem();
    MockSystem(MockSystem const&) = delete;
    MockSystem(MockSystem&&) = delete;
    MockSystem& operator=(MockSystem const&) = delete;
    MockSystem& operator=(MockSystem&&) = delete;
    ~MockSystem() = default;

    [[nodiscard]] core::platform::FileSystem& files() noexcept { return _files; }

    [[nodiscard]] runtime::natives::EntryReader const& entries() const noexcept { return _entries; }

    [[nodiscard]] platform::ProcessProvider const& processes() const noexcept { return _processes; }

    [[nodiscard]] runtime::natives::ProcessControl& control() noexcept { return _control; }

  private:
    /// Accepts every signal for one of the processes, and does nothing. The own process is the last of them.
    class Control final: public runtime::natives::ProcessControl
    {
      public:
        /// @param processes The processes; must outlive this object.
        explicit Control(platform::ProcessProvider const& processes) noexcept: _processes { &processes } {}

        [[nodiscard]] int64_t ownProcess() const override;
        [[nodiscard]] std::expected<void, std::string> send(int64_t process, int64_t signal) override;

      private:
        platform::ProcessProvider const* _processes;
    };

    /// Describes the entries.
    class Entries final: public runtime::natives::EntryReader
    {
      public:
        /// @param files Has the entries that a program makes; must outlive this object.
        explicit Entries(core::platform::FileSystem const& files) noexcept: _files { &files } {}

        [[nodiscard]] std::expected<runtime::natives::EntryStatus, std::error_code> read(
            std::filesystem::path const& path) const override;

      private:
        core::platform::FileSystem const* _files;
    };

    core::platform::testing::InMemoryFileSystem _files;
    Entries _entries { _files };
    platform::testing::MockProcessProvider _processes;
    Control _control { _processes };
};

} // namespace endo::test
