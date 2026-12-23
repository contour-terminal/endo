// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <ranges>
#include <utility>

#include <commands/Endings.hpp>

namespace endo::commands
{

namespace
{
    /// Added to the number of a signal that ended a program.
    constexpr auto SignalBase = 128;

    /// The same on every system that has it.
    constexpr auto PipeSignal = 13;

    /// Whether a stage ended before the program that wrote into its input, for ClosedPipeRule::Order.
    bool endedBefore(Ending const& reader, Ending const& writer)
    {
        // Whoever has read everything ended because the other one did, even if that was noticed first.
        if (reader.hasReadInput)
            return false;
        if (reader.exitTime != 0 && writer.exitTime != 0 && reader.exitTime != writer.exitTime)
            return reader.exitTime < writer.exitTime;
        return reader.endedBefore < writer.endedBefore;
    }
} // namespace

Ending failed(std::int64_t code, std::string message)
{
    return Ending { .error = { .code = code, .message = std::move(message) }, .hasFailed = true };
}

Ending notStarted(std::string_view name, std::string_view reason)
{
    return failed(NotStarted, std::format("cannot start '{}': {}", name, reason));
}

Ending notStarted(std::string_view name, core::platform::PlatformError reason)
{
    return notStarted(name,
                      reason == core::platform::PlatformError::InvalidArgument
                          ? "an argument for a batch file contains a line break"
                          : core::platform::toString(reason));
}

Ending failedWithCode(std::string_view name, int exitCode)
{
    auto const code = toErrorCode(exitCode);
    auto ending = failed(code, std::format("'{}' failed with exit code {}", name, code));
    ending.error.hasSpoken = true;
    return ending;
}

Ending unknownEnding(std::string_view name)
{
    return failed(1, std::format("it is unknown how '{}' ended", name));
}

Ending endingOfProgram(StageSummary const& stage, platform::WaitResult const& result, ClosedPipeRule rule)
{
    if (!result.signaled && result.exitCode == 0)
        return {};
    auto const byPipe =
        result.signaled ? result.signal == PipeSignal : result.exitCode == SignalBase + PipeSignal;
    if (stage.writesToPipe && rule == ClosedPipeRule::Signal && byPipe)
        return {};
    auto ending = result.signaled
                      ? failed(SignalBase + result.signal,
                               std::format("'{}' was ended by signal {}", stage.name, result.signal))
                      : failedWithCode(stage.name, result.exitCode);
    ending.needsReader = stage.writesToPipe && rule == ClosedPipeRule::Order;
    return ending;
}

void noteEnding(std::span<std::optional<Ending>> endings, std::size_t index, Ending ending)
{
    ending.endedBefore = static_cast<std::size_t>(
        std::ranges::count_if(endings, [](auto const& other) { return other.has_value(); }));
    endings[index] = std::move(ending);
}

std::optional<CommandError> errorOf(std::span<std::optional<Ending> const> endings)
{
    auto const* next = static_cast<Ending const*>(nullptr);
    for (auto const& ending: endings | std::views::reverse)
    {
        if (ending->hasFailed && !(ending->needsReader && endedBefore(*next, *ending)))
            return ending->error;
        next = &*ending;
    }
    return std::nullopt;
}

} // namespace endo::commands
