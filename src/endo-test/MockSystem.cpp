// SPDX-License-Identifier: Apache-2.0
#include "MockSystem.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <utility>

namespace endo::test
{

namespace
{
    namespace fs = std::filesystem;

    /// What an entry is.
    enum class EntryKind : uint8_t
    {
        File,
        Directory,
    };

    /// An entry. The data are those of the mode `structured` of the tests before the switch.
    struct MockEntry
    {
        std::string_view name;
        int64_t size;
        int64_t mode;
        int64_t mtime;
        EntryKind kind;
    };

    constexpr auto MockEntries = std::to_array<MockEntry>({
        { .name = "docs", .size = 4096, .mode = 0755, .mtime = 1'700'000'000, .kind = EntryKind::Directory },
        { .name = "hello.txt", .size = 42, .mode = 0644, .mtime = 1'700'001'000, .kind = EntryKind::File },
        { .name = "script.sh", .size = 256, .mode = 0755, .mtime = 1'700'002'000, .kind = EntryKind::File },
    });
} // namespace

MockSystem::MockSystem()
{
    _files.addDirectory(Folder);
    for (auto const& entry: MockEntries)
    {
        auto const path = fs::path { Folder } / entry.name;
        if (entry.kind == EntryKind::Directory)
            _files.addDirectory(path);
        else
            _files.addFile(path,
                           std::string(static_cast<std::size_t>(entry.size), 'x'),
                           static_cast<fs::perms>(entry.mode));
    }
    _files.setCurrentPath(Folder);
    // The same processes as in the tests before the switch.
    _processes.setProcesses({
        { .pid = 1, .ppid = 0, .user = "root", .cpuPercent = 0.1, .memKb = 1024, .command = "/sbin/init" },
        { .pid = 42, .ppid = 1, .user = "alice", .cpuPercent = 15.5, .memKb = 4096, .command = "firefox" },
        { .pid = 100, .ppid = 1, .user = "bob", .cpuPercent = 2.3, .memKb = 2048, .command = "vim" },
    });
}

std::expected<runtime::natives::EntryStatus, std::error_code> MockSystem::Entries::read(
    fs::path const& path) const
{
    if (!_files->exists(path))
        return std::unexpected { std::make_error_code(std::errc::no_such_file_or_directory) };
    auto status = runtime::natives::EntryStatus {
        .size = static_cast<int64_t>(_files->fileSize(path).value_or(0)),
        .mode = static_cast<int64_t>(_files->permissions(path).value_or(fs::perms::none)),
        .mtime = MockEntries.front().mtime,
        .isDir = _files->isDirectory(path),
        .isSymlink = _files->isSymlink(path),
        .target = {},
    };
    auto const rows = std::span { MockEntries };
    auto const row = std::ranges::find(rows, path.filename().generic_string(), &MockEntry::name);
    if (row != rows.end() && path.lexically_normal().parent_path().generic_string() == Folder)
    {
        status.mtime = row->mtime;
        // An in-memory directory has no size and no permissions.
        if (row->kind == EntryKind::Directory)
        {
            status.size = row->size;
            status.mode = row->mode;
        }
    }
    return status;
}

int64_t MockSystem::Control::ownProcess() const
{
    return _processes->listProcesses().back().pid;
}

std::expected<void, std::string> MockSystem::Control::send(int64_t process, int64_t /*signal*/)
{
    if (!std::ranges::contains(_processes->listProcesses(), process, &platform::ProcessEntry::pid))
        return std::unexpected { std::string { "there is no such process" } };
    return {};
}

} // namespace endo::test
