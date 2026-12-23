// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string_view>

namespace endo::runtime
{

/// Where a program writes to.
enum class Stream : uint8_t
{
    Output, ///< Standard output.
    Error,  ///< Standard error.
};

/// Whether the user pressed Ctrl-C.
enum class CtrlC : uint8_t
{
    NotPressed,
    Pressed,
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
    virtual void write(Stream stream, std::string_view text) noexcept = 0;

    /// Hands on what write() may have held back. Called before something else writes to the same place, as a
    /// program does that was started. A host that holds nothing back need not do anything.
    virtual void flush() noexcept {}

    /// Says whether Ctrl-C was pressed since the last call, however often. What that leads to is decided by
    /// Interrupts.
    ///
    /// The first question of a program covers the time before it, too. A host that does not want an older
    /// press to end the program calls this itself before it runs one.
    /// @return Whether it was pressed. The press is used up.
    [[nodiscard]] virtual CtrlC takeInterrupt() noexcept = 0;
};

} // namespace endo::runtime
