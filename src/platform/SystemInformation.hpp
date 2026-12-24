// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Environment.hpp>
#include <core/platform/Types.hpp>

#include <chrono>
#include <ctime>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace endo::platform
{

/// What `uname` tells about a system.
struct SystemNames
{
    std::string system;  ///< The name of the operating system.
    std::string node;    ///< The name of the computer.
    std::string release; ///< The version of the operating system.
    std::string machine; ///< The kind of processor.
};

/// Answers questions about the system, the user and the time. All functions may be called by several threads
/// at the same time.
class SystemInformation
{
  public:
    SystemInformation() = default;
    SystemInformation(SystemInformation const&) = delete;
    SystemInformation(SystemInformation&&) = delete;
    SystemInformation& operator=(SystemInformation const&) = delete;
    SystemInformation& operator=(SystemInformation&&) = delete;
    virtual ~SystemInformation() = default;

    /// @return What `uname` shows, or nothing if the system does not tell.
    [[nodiscard]] virtual std::optional<SystemNames> names() const = 0;

    /// @return The name of the user the process runs as, or nothing if it has none.
    [[nodiscard]] virtual std::optional<std::string> userName() const = 0;

    /// @param user The name of a user; empty for the current one.
    /// @param environment Where the current user's directory is found: in `HOME`, on Windows else in
    /// `USERPROFILE`.
    /// @return The home directory of the user, never empty; or nothing if there is none, or if the system
    /// does not
    ///         tell. For another user, Windows gives the folder of that name beside the current user's
    ///         profile, if there is one.
    [[nodiscard]] virtual std::optional<std::string> homeDirectory(
        std::string_view user, core::Environment const& environment) const = 0;

    /// @return The name of the computer, or nothing if the system does not tell.
    [[nodiscard]] virtual std::optional<std::string> hostName() const = 0;

    /// @return The number of the own process.
    [[nodiscard]] virtual core::platform::ProcessId ownProcess() const = 0;

    /// @return How many processors there are; 0 if that is not known.
    [[nodiscard]] virtual unsigned processorCount() const = 0;

    /// @param environment The variables, some of which may name the directory.
    /// @return The directory for temporary files. It need not exist.
    [[nodiscard]] virtual std::filesystem::path temporaryDirectory(
        core::Environment const& environment) const = 0;

    /// @return The current time.
    [[nodiscard]] virtual std::chrono::system_clock::time_point now() const = 0;

    /// @param time Seconds since the start of 1970.
    /// @return The same time in the time zone of the system.
    [[nodiscard]] virtual std::tm localTime(std::time_t time) const = 0;

    /// @param time Seconds since the start of 1970.
    /// @return The same time in UTC.
    [[nodiscard]] virtual std::tm utcTime(std::time_t time) const = 0;
};

/// @return The one of this system.
[[nodiscard]] SystemInformation const& nativeSystemInformation();

} // namespace endo::platform
