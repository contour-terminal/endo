// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file PipeSupport.hpp
/// @brief What systems do differently when nobody reads a pipe. The implementations are in posix/ and
/// windows/.

#include <cstdint>
#include <thread>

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

/// Makes writing to a pipe that nobody reads an error for this process. On POSIX the signal `SIGPIPE` would
/// end it otherwise. This holds for the whole process and from now on, so the program itself has to decide
/// it, before it runs the first pipeline. Programs that platform::ProcessManager starts still get the signal.
void ignoreClosedPipes() noexcept;

/// Ends the read or write that a thread is waiting in, so that it asks whether to stop. Does nothing where
/// nobody waits without asking. Has to be repeated until the thread has ended, since it may just be about to
/// wait.
/// @param thread A thread that was not joined yet.
void wakeThread(std::thread& thread);

} // namespace endo::commands
