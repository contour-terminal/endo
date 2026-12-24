// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/Types.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string_view>

namespace endo::platform
{

/// What waiting for input ended with.
enum class InputState : std::uint8_t
{
    Waiting, ///< Nothing arrived within the time given.
    Ready,   ///< A read returns at once: with data, or because the input has ended. Or it stops this process,
             ///< since it is a job in the background and the input is its terminal.
    Failed,  ///< The handle cannot be read.
};

/// Waits until a file, pipe or terminal has something to read.
///
/// On Windows a terminal is ready as soon as a key is pressed, while a read waits for the whole line.
/// @param input The handle to wait for.
/// @param timeout How long to wait at most. The wait may end earlier without any input.
/// @return What the wait ended with.
[[nodiscard]] InputState waitForInput(core::platform::NativeHandle input, std::chrono::milliseconds timeout);

/// Reads what a pipe or file has at the moment, and never waits for more.
/// @param input The handle to read from.
/// @param bytes Receives the bytes.
/// @return How many there were; 0 if nothing has arrived, the input has ended, or it cannot be read.
[[nodiscard]] std::size_t readAvailable(core::platform::NativeHandle input, std::span<char> bytes);

/// @param input An open handle.
/// @return How many bytes a regular file has behind the current position; nothing for anything else, such as
/// a
///         pipe or a terminal.
[[nodiscard]] std::optional<std::uintmax_t> remainingSize(core::platform::NativeHandle input);

/// Makes the last bytes that were read from a regular file the next ones to be read.
/// @param input The handle of the file.
/// @param count How many bytes.
/// @return Whether that worked.
[[nodiscard]] bool unread(core::platform::NativeHandle input, std::size_t count);

/// What writing to a handle ended with.
enum class WriteResult : std::uint8_t
{
    Complete, ///< Everything is written.
    Closed,   ///< The output is a pipe that nobody reads any more.
    Failed,   ///< Any other error, such as a full disk.
    Stopped,  ///< It was asked to end while it waited for the other side. A part may be written.
};

/// Writes all of @p text, waiting as often as the other side needs.
///
/// On POSIX, a pipe that nobody reads any more also raises `SIGPIPE`, whose default action ends the process.
/// This function leaves that to the process: only one that ignores the signal gets @ref WriteResult::Closed.
/// @param output The handle to write to.
/// @param text The bytes to write.
/// @param stop Whether to end soon. Asked ten times a second, so not at all for a text that is written at
/// once.
///             Empty means never. Windows cannot wait for a pipe to take something, so there it is not asked.
/// @return Whether they were written.
[[nodiscard]] WriteResult writeAll(core::platform::NativeHandle output,
                                   std::string_view text,
                                   std::function<bool()> const& stop = {});

/// The same without the signal: a pipe that nobody reads any more gives @ref WriteResult::Closed, whatever
/// the process does with `SIGPIPE`.
/// @param output The handle to write to.
/// @param text The bytes to write.
/// @return Whether they were written.
[[nodiscard]] WriteResult writeAllUnsignalled(core::platform::NativeHandle output, std::string_view text);

} // namespace endo::platform
