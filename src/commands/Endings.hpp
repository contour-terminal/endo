// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file Endings.hpp
/// @brief What the ends of its stages mean for a pipeline. Only for the runner itself.

#include <core/platform/PlatformError.hpp>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <commands/CommandError.hpp>
#include <commands/PipeSupport.hpp>
#include <platform/WaitResult.hpp>

namespace endo::commands
{

/// The code of an error if something could not be started.
inline constexpr auto NotStarted = std::int64_t { 126 };

/// The number of the signal of Ctrl-C, the same on every system that has it.
inline constexpr auto InterruptSignal = 2;

/// What Windows ends a program with that does not handle Ctrl-C (STATUS_CONTROL_C_EXIT).
inline constexpr auto WindowsInterrupted = std::bit_cast<int>(0xC000'013AU);

/// What has to be known of a stage once it has ended.
struct StageSummary
{
    std::string name;          ///< As it was written.
    bool writesToPipe = false; ///< Whether the next stage reads its output or errors.
};

/// How a stage ended.
struct Ending
{
    CommandError error;          ///< Only if it failed.
    bool hasFailed = false;      ///< Whether the pipeline fails with it.
    bool needsReader = false;    ///< Whether it has not failed if the next stage ended before it.
    bool wasInterrupted = false; ///< Whether Ctrl-C ended it.
    bool wasSignaled = false;    ///< Whether a signal ended it, also if that is no failure. Only for jobs.
    bool hasReadInput = false;   ///< Whether it is known to have read its input to the end.
    bool lacksReader = false;    ///< Whether nobody reads the standard output of endo it wrote to.
    std::uint64_t exitTime = 0;  ///< Of a program, see platform::WaitResult.
    std::size_t endedBefore = 0; ///< How many stages were known to have ended before it.
};

/// The code of an error is this plus the number of the signal if a signal ended the program.
constexpr auto SignalBase = 128;

/// @return The ending of a stage that failed.
[[nodiscard]] Ending failed(std::int64_t code, std::string message);

/// @return The ending of a stage that could not be started.
[[nodiscard]] Ending notStarted(std::string_view name, std::string_view reason);

/// @return The ending of a stage whose program the system did not start.
[[nodiscard]] Ending notStarted(std::string_view name, core::platform::PlatformError reason);

/// @return The ending of a stage with an exit code that is not 0.
[[nodiscard]] Ending failedWithCode(std::string_view name, int exitCode);

/// @return The ending of a program that the system tells nothing about.
[[nodiscard]] Ending unknownEnding(std::string_view name);

/// @return What the end of a program means. Ending::wasInterrupted is left to the caller.
[[nodiscard]] Ending endingOfProgram(StageSummary const& stage,
                                     platform::WaitResult const& result,
                                     ClosedPipeRule rule);

/// Notes how a stage has ended.
/// @param endings Those of all stages, in the order of the pipeline.
/// @param index The number of the stage.
/// @param ending How it ended.
void noteEnding(std::span<std::optional<Ending>> endings, std::size_t index, Ending ending);

/// @param endings Those of all stages, all of which have ended.
/// @return The error of the last stage that failed, or nothing.
[[nodiscard]] std::optional<CommandError> errorOf(std::span<std::optional<Ending> const> endings);

} // namespace endo::commands
