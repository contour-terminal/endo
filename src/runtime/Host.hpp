// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string_view>

#include <platform/Streams.hpp>

namespace endo::runtime
{

/// Where a program writes to.
enum class Stream : uint8_t
{
    Output, ///< Standard output.
    Error,  ///< Standard error.
};

/// Whether the user pressed Ctrl-C, or the program is to stop as if they had.
enum class CtrlC : uint8_t
{
    NotPressed,
    Pressed,
    /// Nobody pressed it, but another thread has failed, so what runs here is not needed any more. A cleanup
    /// is not affected, however often this is said.
    NotNeeded,
};

/// What a session needs from its surroundings.
///
/// It is called on the thread that uses the session, while a program runs, and must not throw or run anything
/// in that session.
class Host
{
  public:
    Host() = default;
    Host(Host const&) = delete;
    Host(Host&&) = delete;
    Host& operator=(Host const&) = delete;
    Host& operator=(Host&&) = delete;
    virtual ~Host() = default;

    /// Writes what a program prints, or a message of the session.
    /// @param stream Where to.
    /// @param text The text, with its line ends.
    /// @return Whether it could be written. A host that keeps text back may learn that late, and says it at
    /// the
    ///         next write() or flush(). After WriteResult::Closed, which says that nobody reads the stream
    ///         any more, the program is stopped; after other failures it goes on.
    [[nodiscard]] virtual platform::WriteResult write(Stream stream, std::string_view text) noexcept = 0;

    /// Writes out everything that write() has kept back, for both streams: a command is about to write to
    /// the same places itself, or is doing so, or the program is going to wait.
    /// @return As write().
    [[nodiscard]] virtual platform::WriteResult flush() noexcept = 0;

    /// Says whether Ctrl-C was pressed since the last call, however often. What that leads to is decided by
    /// Interrupts.
    ///
    /// The first question of a program covers the time before it, too. A host that does not want an older
    /// press to end the program calls this itself before it runs one.
    /// @return Whether it was pressed. The press is used up.
    [[nodiscard]] virtual CtrlC takeInterrupt() noexcept = 0;
};

} // namespace endo::runtime
