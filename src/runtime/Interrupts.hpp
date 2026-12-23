// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string_view>

#include <runtime/Host.hpp>
#include <runtime/RuntimeModule.hpp>

namespace endo::runtime
{

/// Why a program was told to stop.
enum class StopReason : uint8_t
{
    None,        ///< It was not.
    CtrlC,       ///< Ctrl-C was pressed.
    NobodyReads, ///< Nobody reads its output any more.
};

/// The rules for Ctrl-C: what a program is to do when it asks.
///
/// - While the program runs normally, a press ends it, and its cleanup runs.
/// - A press that is older than the cleanup counts together with the one that ended the program.
/// - The first press during cleanup prints a warning. The program ends once the cleanup is done.
/// - The next one abandons the cleanup.
///
/// If nobody reads its output any more, the program is stopped as by a press, once and without a warning.
class Interrupts
{
  public:
    /// What the first press during cleanup prints.
    static constexpr auto Warning =
        std::string_view { "Cleaning up. Press Ctrl-C again to stop without cleaning up.\n" };

    /// @param host Knows about Ctrl-C and prints the warning; must outlive this object.
    explicit Interrupts(Host& host) noexcept: _host { &host } {}

    /// Forgets the presses of the program before. To be called before a program starts.
    void startProgram() noexcept
    {
        _state = State::NotWarned;
        _reader = Reader::Present;
        _stopReason = StopReason::None;
    }

    /// Notes how writing the output of a program ended.
    /// @param result What the host said.
    void noteWritten(platform::WriteResult result) noexcept
    {
        if (result == platform::WriteResult::Closed && _reader == Reader::Present)
            _reader = Reader::Gone;
    }

    /// Answers a program that asks for Ctrl-C.
    /// @param phase What the program is doing.
    /// @return What it is to do now.
    [[nodiscard]] InterruptAnswer answer(InterruptPhase phase) noexcept;

    /// As answer(), but only for Ctrl-C: for a command, which runs to its end if nobody reads the output.
    /// @param phase What the program is doing.
    /// @return What it is to do now.
    [[nodiscard]] InterruptAnswer answerCtrlC(InterruptPhase phase) noexcept;

    /// As answer(), but does not ask for Ctrl-C.
    /// @param phase What the program is doing.
    /// @return What it is to do now.
    [[nodiscard]] InterruptAnswer answerReader(InterruptPhase phase) noexcept;

    /// @return Why the program was told to stop, last.
    [[nodiscard]] StopReason stopReason() const noexcept { return _stopReason; }

    /// @return Whether the program was told to abandon its cleanup.
    [[nodiscard]] bool isCleanupAbandoned() const noexcept { return _state == State::Abandoned; }

  private:
    /// How far repeated presses during cleanup have come.
    enum class State : uint8_t
    {
        NotWarned,
        Warned,
        Abandoned,
    };

    /// Whether somebody reads the output.
    enum class Reader : uint8_t
    {
        Present,
        Gone, ///< Not any more, and the program goes on so far.
        Done, ///< Not any more, and the program is ending because of that or of something else.
    };

    Host* _host;                               ///< Never null.
    State _state = State::NotWarned;           ///< Of the program that is running.
    Reader _reader = Reader::Present;          ///< Of its output.
    StopReason _stopReason = StopReason::None; ///< Why it was told to stop.
};

} // namespace endo::runtime
