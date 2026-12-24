// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/SignalClaim.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include <commands/Pipeline.hpp>
#include <platform/Streams.hpp>
#include <runtime/Host.hpp>

/// @file ProcessHost.hpp
/// The standard streams and the Ctrl-C of this process, for the programs of a session.

namespace endo::engine
{

/// Notes a press of Ctrl-C that this process did not see, see commands::Services::noteInterrupt.
void notePress() noexcept;

/// What to do if whoever started this process wants it to ignore Ctrl-C.
enum class IgnoredInterrupt : uint8_t
{
    StaysIgnored, ///< Ignore it, as `sh` does for `endo FILE &`.
    IsCaught,     ///< Note it all the same: a shell that a user types in.
};

/// Notes Ctrl-C for the programs of a session as long as it exists. Before and after that, the key does what
/// it did before. There can only be one.
///
/// Must exist before core::platform::SignalHandler::initialize() is called: on Linux that would take the
/// signal, and each question for it would be a system call.
class InterruptCatcher
{
  public:
    /// @param ignored What to do if the signal is ignored.
    explicit InterruptCatcher(IgnoredInterrupt ignored);
    InterruptCatcher(InterruptCatcher const&) = delete;
    InterruptCatcher(InterruptCatcher&&) = delete;
    InterruptCatcher& operator=(InterruptCatcher const&) = delete;
    InterruptCatcher& operator=(InterruptCatcher&&) = delete;
    ~InterruptCatcher();

  private:
    /// Keeps the signal away from SignalHandler. Nothing on Windows, where that asks the console and
    /// ProcessHost asks it.
    std::optional<core::platform::SignalClaim> _claim;
    void (*_before)(int); ///< What handled the signal before.
};

/// How long what is open may take to close once the terminal is gone.
constexpr auto ClosingPatience = std::chrono::seconds { 2 };

/// Notes SIGHUP, which comes when the terminal goes away, as long as it exists. It counts as Ctrl-C for the
/// program that runs, and after ClosingPatience as another one with each question, so that nothing goes on
/// for ever. Does nothing if whoever started this process wants it to ignore the signal, as `nohup` does, and
/// on Windows, where there is none. There can only be one.
class HangUpCatcher
{
  public:
    HangUpCatcher();
    HangUpCatcher(HangUpCatcher const&) = delete;
    HangUpCatcher(HangUpCatcher&&) = delete;
    HangUpCatcher& operator=(HangUpCatcher const&) = delete;
    HangUpCatcher& operator=(HangUpCatcher&&) = delete;
    ~HangUpCatcher();
};

/// @return Whether SIGHUP means something to this process: not if whoever started it wants it to ignore the
///         signal, and never on Windows.
[[nodiscard]] bool heedsHangUp() noexcept;

/// @return Whether SIGHUP has come. It can come after the end of the terminal's input, or not at all if this
///         shell runs in another one.
[[nodiscard]] bool hasHungUp() noexcept;

/// Lets ClosingPatience begin anew, after a program that would not end.
void renewClosingPatience() noexcept;

/// Ends this process as SIGHUP does, so that whoever started it learns why. Returns if heedsHangUp()
/// is false.
void endByHangUp() noexcept;

/// Lets a program use the standard streams of this process. Output for anything but a terminal is collected
/// and written in large pieces, but always before errors that come after it.
class ProcessHost final: public runtime::Host
{
  public:
    /// @param streams Where to write to.
    explicit ProcessHost(commands::StandardHandles const& streams);
    ProcessHost(ProcessHost const&) = delete;
    ProcessHost(ProcessHost&&) = delete;
    ProcessHost& operator=(ProcessHost const&) = delete;
    ProcessHost& operator=(ProcessHost&&) = delete;
    ~ProcessHost() override;

    [[nodiscard]] platform::WriteResult write(runtime::Stream stream,
                                              std::string_view text) noexcept override;
    [[nodiscard]] platform::WriteResult flush() noexcept override;

    /// Reports a press only while there is an InterruptCatcher.
    [[nodiscard]] runtime::CtrlC takeInterrupt() noexcept override;

  private:
    commands::StandardHandles _streams;
    std::size_t _mostKept; ///< How much is kept: nothing for a terminal.
    std::string _kept;     ///< Output to be written. Has all of its memory from the start.
};

} // namespace endo::engine
