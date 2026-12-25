// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/FileSystem.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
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
    /// Its exit code as a number without a sign, or 128 and the number of the signal that ended it, or 127 if
    /// the program was not found, or 126 if it could not be started.
    int64_t code = 0;

    /// The same for people.
    std::string message;

    /// @return Whether both say the same.
    [[nodiscard]] bool operator==(CommandError const&) const = default;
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
        Environment const& environment;             ///< Finds programs.
        core::platform::FileSystem const& files;    ///< Where they are.
        platform::ProcessManager& manager;          ///< Starts programs.
        platform::ProcessProvider const& provider;  ///< Knows what runs.
        ProcessControl& control;                    ///< Sends signals.
        Pauser& pauser;                             ///< Waits for a Ctrl-C that is on its way.
        std::filesystem::path endoProgram = "endo"; ///< Runs WebAssembly files.
        StandardStreams streams = {};               ///< What programs read and write.
    };

    /// @param dependencies What the functions work with.
    explicit Processes(Dependencies dependencies) noexcept: _dependencies { std::move(dependencies) } {}

    /// Runs a program and waits for it. It shares standard input, output and error with endo.
    ///
    /// It also is in endo's process group, so a terminal tells it about Ctrl-C itself, and this goes on
    /// waiting. If the program ends by that, exec() was stopped. Otherwise the program has dealt with it, as
    /// an editor does, and nothing is left of it. After a press from before the start, nothing starts.
    /// @param program The name or the path of the program.
    /// @param arguments Its arguments.
    /// @param stop Is asked once before the program starts and once after it has ended; after one that Ctrl-C
    ///             ended, again for a few milliseconds, as endo can learn of the press later than the
    ///             program.
    /// @return Nothing if it was stopped; otherwise success for the exit code 0, or the error. That has the
    ///         code 1 if the system does not tell how the program ended.
    [[nodiscard]] std::optional<std::expected<void, CommandError>> exec(
        std::string_view program, std::span<std::string const> arguments, StopQuestion const& stop);

    /// Runs a program that nobody watches, and waits for it. Its input and output are the null device, and it
    /// is in a process group of its own, so Ctrl-C in a terminal does not reach it.
    /// @param program The name or the path of the program.
    /// @param arguments Its arguments.
    /// @param stop Is asked all the time. If it says yes, the program and its group are ended, by force if
    /// need
    ///             be.
    /// @param errors Receives the start of what the program writes as errors.
    /// @return As exec().
    [[nodiscard]] std::optional<std::expected<void, CommandError>> execDetached(
        std::string_view program,
        std::span<std::string const> arguments,
        StopQuestion const& stop,
        std::string& errors);

    /// @param stop Is asked before and, where the system is asked about one process after the other, between
    ///             them.
    /// @return The running processes, by their number, the own one always among them; nothing if it was
    ///         stopped.
    [[nodiscard]] std::optional<std::vector<ProcessInfo>> list(StopQuestion const& stop) const;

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
    /// Finds a program.
    /// @return What to start, or why it cannot run.
    [[nodiscard]] std::expected<platform::SpawnConfig, CommandError> configOf(
        std::string_view program, std::span<std::string const> arguments) const;

    /// Starts a program.
    /// @return The process, or why it did not start.
    [[nodiscard]] std::expected<core::platform::ProcessId, CommandError> start(
        std::string_view program, platform::SpawnConfig const& config);

    Dependencies _dependencies; ///< What the functions work with.
};

} // namespace endo::runtime::natives
