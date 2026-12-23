// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file PipeSupport.hpp
/// @brief What systems do differently when nobody reads a pipe. The implementations are in posix/ and
/// windows/.

#include <core/platform/Types.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>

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

/// Writes a text into a pipe until all of it is written, nobody reads any more, or there is no use in it.
/// @param pipe The end to write to. It does not wait any more after this call, so it must not be shared.
/// @param text The bytes to write.
/// @param stop Whether to give up. Asked while the pipe is full.
void feedPipe(core::platform::NativeHandle pipe, std::string_view text, std::function<bool()> const& stop);

} // namespace endo::commands
