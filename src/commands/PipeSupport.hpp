// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file PipeSupport.hpp
/// @brief What systems do differently when nobody reads a pipe. The implementations are in posix/ and
/// windows/.

#include <core/platform/Types.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <thread>

#include <platform/Streams.hpp>

namespace endo::commands
{

/// How to tell that a program ended because nobody read its output any more.
enum class ClosedPipeRule : std::uint8_t
{
    Signal, ///< The system ended it with `SIGPIPE`.
    Order,  ///< There is no such signal, but whoever read the output ended before it.
};

/// @return The rule of the system this runs on.
[[nodiscard]] ClosedPipeRule nativeClosedPipeRule() noexcept;

/// While it lives, this process gets an error when it writes to a pipe that nobody reads, and goes on. On
/// POSIX the signal `SIGPIPE` would end it otherwise.
class ClosedPipeGuard
{
  public:
    ClosedPipeGuard();
    ~ClosedPipeGuard();
    ClosedPipeGuard(ClosedPipeGuard const&) = delete;
    ClosedPipeGuard(ClosedPipeGuard&&) = delete;
    ClosedPipeGuard& operator=(ClosedPipeGuard const&) = delete;
    ClosedPipeGuard& operator=(ClosedPipeGuard&&) = delete;

  private:
    struct Previous;                     ///< What the system did before.
    std::unique_ptr<Previous> _previous; ///< Null where nothing was changed.
};

/// Writes a text, unless it has to stop while the other side does not read. On Windows it also needs
/// wakeThread().
/// @param output Where to write: a pipe, a file or a terminal.
/// @param text The bytes to write.
/// @param stop Whether to give up. Asked again and again.
/// @return What platform::writeAll() returns, or nothing if it had to stop.
[[nodiscard]] std::optional<platform::WriteResult> writeUnlessStopped(core::platform::NativeHandle output,
                                                                      std::string_view text,
                                                                      std::function<bool()> const& stop);

/// Ends the read or write that a thread is waiting in, so that it asks whether to stop. Does nothing where
/// nobody waits without asking. Has to be repeated until the thread has ended, since it may just be about to
/// wait.
/// @param thread A thread that was not joined yet.
void wakeThread(std::thread& thread);

} // namespace endo::commands
