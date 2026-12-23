// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Clock.hpp>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string_view>

#include <runtime/Host.hpp>
#include <runtime/RuntimeModule.hpp>

namespace endo::runtime
{

/// The rules for Ctrl-C and for a time limit: what a program is to do when it asks.
///
/// - While the program runs normally, a press ends it, and its cleanup runs.
/// - A press that is older than the cleanup counts together with the one that ended the program.
/// - The first press during cleanup prints a warning. The program ends once the cleanup is done.
/// - The next one abandons the cleanup.
///
/// With a time limit also:
///
/// - When it is reached, this counts as a press, but without a warning.
/// - The cleanup of a program that was ended has CleanupLimit; so has one that runs when the limit is
/// reached.
///   After that it is abandoned.
class Interrupts
{
  public:
    /// What the first press during cleanup prints.
    static constexpr auto Warning =
        std::string_view { "Cleaning up. Press Ctrl-C again to stop without cleaning up.\n" };

    /// How long the cleanup may take of a program that has a time limit and was ended.
    static constexpr auto CleanupLimit = std::chrono::milliseconds { 500 };

    /// What ended a program first.
    enum class Reason : uint8_t
    {
        None,  ///< Nothing of what is decided here.
        Press, ///< Ctrl-C.
        Limit, ///< The time limit.
    };

    /// @param host Knows about Ctrl-C and prints the warning; must outlive this object.
    /// @param clock Measures the time limit; must outlive this object.
    Interrupts(Host& host, core::IClock const& clock) noexcept: _host { &host }, _clock { &clock } {}

    /// Forgets the presses of the program before. To be called before a program starts.
    /// @param limit How long it may run; nothing for as long as it wants.
    void startProgram(std::optional<std::chrono::milliseconds> limit = std::nullopt) noexcept;

    /// Answers a program that asks for Ctrl-C.
    /// @param phase What the program is doing.
    /// @return What it is to do now.
    [[nodiscard]] InterruptAnswer answer(InterruptPhase phase) noexcept;

    /// @return Whether the program was told to abandon its cleanup.
    [[nodiscard]] bool isCleanupAbandoned() const noexcept { return _state == State::Abandoned; }

    /// @return Whether the program has a time limit.
    [[nodiscard]] bool isLimited() const noexcept { return _deadline.has_value(); }

    /// @return Why the program was told to end, if it was.
    [[nodiscard]] Reason reason() const noexcept { return _reason; }

  private:
    /// How far repeated presses during cleanup have come.
    enum class State : uint8_t
    {
        NotWarned,
        Warned,
        Abandoned,
    };

    /// Answers a press.
    [[nodiscard]] InterruptAnswer answerPress(InterruptPhase phase) noexcept;

    /// Answers as the time says; only with a limit.
    [[nodiscard]] InterruptAnswer answerTime(InterruptPhase phase) noexcept;

    /// Notes why the program ends, unless that is known already.
    void note(Reason reason) noexcept;

    Host* _host;                                    ///< Never null.
    core::IClock const* _clock;                     ///< Never null.
    State _state = State::NotWarned;                ///< Of the program that is running.
    Reason _reason = Reason::None;                  ///< The same.
    std::optional<core::SteadyTimePoint> _deadline; ///< For what the program does now.
    bool _isDeadlineOfCleanup = false;              ///< Whether that is the last one.
};

} // namespace endo::runtime
