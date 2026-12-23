// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string_view>

#include <runtime/Host.hpp>
#include <runtime/RuntimeModule.hpp>

namespace endo::runtime
{

/// The rules for Ctrl-C: what a program is to do when it asks.
///
/// - While the program runs normally, a press ends it, and its cleanup runs.
/// - A press that is older than the cleanup counts together with the one that ended the program.
/// - The first press during cleanup prints a warning. The program ends once the cleanup is done.
/// - The next one abandons the cleanup.
class Interrupts
{
  public:
    /// What the first press during cleanup prints.
    static constexpr auto Warning =
        std::string_view { "Cleaning up. Press Ctrl-C again to stop without cleaning up.\n" };

    /// @param host Knows about Ctrl-C and prints the warning; must outlive this object.
    explicit Interrupts(Host& host) noexcept: _host { &host } {}

    /// Forgets the presses of the program before. To be called before a program starts.
    void startProgram() noexcept { _state = State::NotWarned; }

    /// Answers a program that asks for Ctrl-C.
    /// @param phase What the program is doing.
    /// @return What it is to do now.
    [[nodiscard]] InterruptAnswer answer(InterruptPhase phase) noexcept;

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

    Host* _host;                     ///< Never null.
    State _state = State::NotWarned; ///< Of the program that is running.
};

} // namespace endo::runtime
