// SPDX-License-Identifier: Apache-2.0
#include <cerrno>
#include <csignal>
#include <utility>

#include <sys/stat.h>
#include <sys/types.h>

#include <unistd.h>

#include <runtime/natives/System.hpp>

namespace endo::runtime::natives
{

namespace
{
    /// The bits for reading, writing and executing.
    constexpr auto PermissionBits = 0777U;

    /// The reason of the last failed call.
    std::error_code lastError()
    {
        return { errno, std::generic_category() };
    }

    class PosixEntryReader final: public EntryReader
    {
      public:
        [[nodiscard]] std::expected<EntryStatus, std::error_code> read(
            std::filesystem::path const& path) const override
        {
            struct stat status {};
            if (::lstat(path.c_str(), &status) != 0)
                return std::unexpected(lastError());
            auto result = EntryStatus {
                .size = static_cast<int64_t>(status.st_size),
                .mode = static_cast<int64_t>(status.st_mode & PermissionBits),
                .mtime = static_cast<int64_t>(status.st_mtime),
                .isDir = S_ISDIR(status.st_mode),
                .isSymlink = S_ISLNK(status.st_mode),
                .target = {},
            };
            if (result.isSymlink)
            {
                auto ignored = std::error_code {};
                result.target = std::filesystem::read_symlink(path, ignored);
            }
            return result;
        }
    };

    class PosixProcessControl final: public ProcessControl
    {
      public:
        [[nodiscard]] int64_t ownProcess() const override { return ::getpid(); }

        [[nodiscard]] std::expected<void, std::string> send(int64_t process, int64_t signal) override
        {
            if (!std::in_range<pid_t>(process))
                return std::unexpected("there is no such process");
            if (!std::in_range<int>(signal))
                return std::unexpected("there is no such signal");
            if (::kill(static_cast<pid_t>(process), static_cast<int>(signal)) != 0)
                return std::unexpected(lastError().message());
            return {};
        }
    };
} // namespace

SystemConventions nativeSystemConventions()
{
    return {};
}

std::unique_ptr<EntryReader> nativeEntryReader()
{
    return std::make_unique<PosixEntryReader>();
}

std::unique_ptr<ProcessControl> nativeProcessControl()
{
    return std::make_unique<PosixProcessControl>();
}

} // namespace endo::runtime::natives
