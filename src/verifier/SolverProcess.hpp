// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

/// @file SolverProcess.hpp
/// Talks with a process that answers questions.
namespace endo::verifier
{

/// Why no answer comes.
enum class Silence : std::uint8_t
{
    Ended,   ///< The process has ended, or said something that is no message.
    TooLate, ///< It has not answered in time.
};

/// A process that gets texts and answers each with one. It ends with this object, whatever it is doing.
class SolverProcess
{
  public:
    SolverProcess() = default;
    SolverProcess(SolverProcess const&) = delete;
    SolverProcess(SolverProcess&&) = delete;
    SolverProcess& operator=(SolverProcess const&) = delete;
    SolverProcess& operator=(SolverProcess&&) = delete;
    virtual ~SolverProcess() = default;

    /// @return Nothing, or Ended if nobody is there who could read it.
    [[nodiscard]] virtual std::expected<void, Silence> send(std::string_view text) = 0;

    /// @param limit How long to wait.
    /// @return The next text from the process.
    [[nodiscard]] virtual std::expected<std::string, Silence> receive(std::chrono::milliseconds limit) = 0;
};

/// @param program The path of a program that talks as runSolverWorker() does.
/// @param arguments Its arguments.
/// @return The running process, or null if it could not be started.
[[nodiscard]] std::unique_ptr<SolverProcess> startSolverProcess(std::filesystem::path const& program,
                                                                std::vector<std::string> arguments);

} // namespace endo::verifier
