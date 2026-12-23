// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/FileSystem.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <platform/Process.hpp>
#include <platform/ProcessProvider.hpp>
#include <runtime/natives/Clock.hpp>
#include <runtime/natives/Environment.hpp>
#include <runtime/natives/System.hpp>

namespace endo::runtime::natives
{

/// Why a command failed.
struct CommandError
{
    /// Its exit code, or 128 and the number of the signal that ended it, or 127 if the program was not found,
    /// or 126 if it could not be started.
    int64_t code = 0;

    /// The same for people.
    std::string message;
};

/// A running process. What the system does not tell is empty or 0.
struct ProcessInfo
{
    int64_t pid = 0;     ///< Its number.
    int64_t ppid = 0;    ///< The number of the process that started it.
    std::string user;    ///< Whose it is.
    double cpu = 0;      ///< In percent.
    int64_t mem = 0;     ///< The memory it uses, in bytes.
    std::string command; ///< What runs.
};

/// `exec`, `ps`, `Process.kill` and `Process.signal`.
class Processes
{
  public:
    /// What the functions work with. All of it must outlive the object.
    struct Dependencies
    {
        Environment const& environment;            ///< Finds programs.
        core::platform::FileSystem const& files;   ///< Where they are.
        platform::ProcessManager& manager;         ///< Starts programs.
        platform::ProcessProvider const& provider; ///< Knows what runs.
        ProcessControl& control;                   ///< Sends signals.
        Pauser& pauser;                            ///< Lets time pass while a program runs.
    };

    /// @param dependencies What the functions work with.
    explicit Processes(Dependencies const& dependencies) noexcept: _dependencies { dependencies } {}

    /// Runs a program and waits for it. It shares standard input, output and error with endo.
    ///
    /// If it is to stop, the program gets a moment to end by itself, since a terminal tells it about Ctrl-C
    /// too. After that it is asked to end, and at last it is ended.
    /// @param program The name or the path of the program.
    /// @param arguments Its arguments.
    /// @param stop Is asked again and again while the program runs.
    /// @return Nothing if it was stopped; otherwise success for the exit code 0, or the error.
    [[nodiscard]] std::optional<std::expected<void, CommandError>> exec(
        std::string_view program, std::span<std::string const> arguments, StopQuestion const& stop);

    /// @return The running processes, by their number. The own one is always there.
    [[nodiscard]] std::vector<ProcessInfo> list() const;

    /// Asks a process to end; on Windows it ends at once.
    /// @param process The number of the process.
    /// @return Nothing, or why it could not be asked.
    [[nodiscard]] std::expected<void, std::string> kill(int64_t process);

    /// Sends a signal to a process; on Windows any but 0 ends it.
    /// @param signal The number of the signal. 0 only checks whether the process can be reached.
    /// @param process The number of the process.
    /// @return Nothing, or why it was not sent.
    [[nodiscard]] std::expected<void, std::string> signal(int64_t signal, int64_t process);

  private:
    /// How a process ended, if it has.
    using Ending = std::expected<std::optional<platform::WaitResult>, core::platform::PlatformError>;

    /// Looks whether a process has ended.
    [[nodiscard]] Ending endingOf(core::platform::ProcessId process);

    /// Makes a process end.
    void end(core::platform::ProcessId process);

    Dependencies _dependencies; ///< What the functions work with.
};

} // namespace endo::runtime::natives
