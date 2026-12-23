// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/Types.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

#include <platform/ProgramSearch.hpp>
#include <runtime/natives/Paths.hpp>

/// What the built-in functions need from the operating system beyond the interfaces of core-cpp and
/// src/platform. The implementations are in posix/ and windows/.
namespace endo::runtime::natives
{

/// How a system does what others do differently. The default is a POSIX system.
struct SystemConventions
{
    /// How paths are written.
    PathStyle pathStyle = PathStyle::Posix;

    /// The endings of programs if `PATHEXT` names none. Empty if programs need no ending.
    std::span<std::string_view const> programEndings;

    /// Asks the system for its directory for temporary files. Not set if only variables name it.
    std::function<std::string()> temporaryDirectory;

    /// See platform::ProgramRules::known.
    platform::ProgramTable const* knownPrograms = nullptr;
};

/// @return The conventions of this system.
[[nodiscard]] SystemConventions nativeSystemConventions();

/// What the system knows about an entry of a directory. A symbolic link is described itself, and not what it
/// leads to.
struct EntryStatus
{
    int64_t size = 0;             ///< In bytes.
    int64_t mode = 0;             ///< The permissions, as on Unix.
    int64_t mtime = 0;            ///< The last change, in seconds since the start of 1970.
    bool isDir = false;           ///< Whether it is a directory.
    bool isSymlink = false;       ///< Whether it is a symbolic link.
    std::filesystem::path target; ///< Where a symbolic link points to; empty for others or if unknown.
};

/// Describes the entries of directories. core-cpp's FileInfoProvider lists whole directories, but does not
/// say why it cannot, and takes `*`, `?` and `[` in every part of a path for a pattern.
class EntryReader
{
  public:
    EntryReader() = default;
    EntryReader(EntryReader const&) = delete;
    EntryReader(EntryReader&&) = delete;
    EntryReader& operator=(EntryReader const&) = delete;
    EntryReader& operator=(EntryReader&&) = delete;
    virtual ~EntryReader() = default;

    /// @param path The entry.
    /// @return What is there, or why that cannot be told.
    [[nodiscard]] virtual std::expected<EntryStatus, std::error_code> read(
        std::filesystem::path const& path) const = 0;
};

/// @return The one of this system.
[[nodiscard]] std::unique_ptr<EntryReader> nativeEntryReader();

/// The streams of the programs that `exec` starts. One that is invalid is that of this process.
struct StandardStreams
{
    core::platform::NativeHandle input = core::platform::InvalidHandle;  ///< What they read.
    core::platform::NativeHandle output = core::platform::InvalidHandle; ///< What they print to.
    core::platform::NativeHandle errors = core::platform::InvalidHandle; ///< What they write errors to.
};

/// Reaches processes by their number, also those that endo did not start, which on Windows
/// platform::ProcessManager cannot.
class ProcessControl
{
  public:
    ProcessControl() = default;
    ProcessControl(ProcessControl const&) = delete;
    ProcessControl(ProcessControl&&) = delete;
    ProcessControl& operator=(ProcessControl const&) = delete;
    ProcessControl& operator=(ProcessControl&&) = delete;
    virtual ~ProcessControl() = default;

    /// @return The number of the own process.
    [[nodiscard]] virtual int64_t ownProcess() const = 0;

    /// Sends a signal.
    /// @param process The number of the process, at least 1.
    /// @param signal The number of the signal. 0 only checks whether the process can be reached.
    /// @return Nothing, or why it was not sent.
    [[nodiscard]] virtual std::expected<void, std::string> send(int64_t process, int64_t signal) = 0;
};

/// @return The one of this system.
[[nodiscard]] std::unique_ptr<ProcessControl> nativeProcessControl();

} // namespace endo::runtime::natives
