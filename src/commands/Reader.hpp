// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/Types.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <istream>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace endo::commands
{

/// The exit code of a command that ended because it was asked to, for example by Ctrl-C.
constexpr auto StoppedExitCode = 130;

/// Why reading ended before the end of the input.
enum class ReadError : std::uint8_t
{
    Failed,  ///< The system reported an error.
    Stopped, ///< The command has to end.
};

/// @return The exit code of a command whose reading ended with @p error.
[[nodiscard]] constexpr int exitCodeOf(ReadError error) noexcept
{
    return error == ReadError::Stopped ? StoppedExitCode : 1;
}

/// How a line of the input ends.
enum class LineEnd : std::uint8_t
{
    EndOfInput, ///< The input ends without a line break.
    LineBreak,  ///< With `\n`, which is not part of the text.
};

/// One line of the input.
struct InputLine
{
    std::string_view text;             ///< The line without `\n`. A `\r` before that stays.
    LineEnd end = LineEnd::EndOfInput; ///< How it ends.
};

/// Reads a file, pipe or terminal by blocks and lines, and gives them out as soon as they arrive.
///
/// Before every block it asks whether the command has to end, and while it waits for input it asks ten times
/// a second. A stream cannot be waited for, so there it asks only between blocks.
///
/// A regular file is read only up to the size it has when the reader is made. Otherwise a command whose
/// output goes to the end of its own input, as in `cat f >> f`, would never end. A file whose size is 0 is
/// read to its end once, since Linux gives this size for files in /proc.
///
/// All texts it returns are valid until the next call. After the end of the input, the next call tries to
/// read again: a file may have grown, and a terminal can be read on after Ctrl-D.
class LineReader
{
  public:
    /// @param input The handle to read. The caller closes it.
    /// @param stop Whether the command has to end soon. Must outlive the reader.
    LineReader(core::platform::NativeHandle input, std::function<bool()> const& stop) noexcept;

    /// @param input The stream to read. Must outlive the reader.
    /// @param stop Whether the command has to end soon. Must outlive the reader.
    /// @param size How many bytes to read at most if that is not 0; nothing for all, also those added later.
    LineReader(std::istream& input,
               std::function<bool()> const& stop,
               std::optional<std::uintmax_t> size = std::nullopt) noexcept;

    /// @return What arrived next, never empty; nothing at the end of the input.
    [[nodiscard]] std::expected<std::optional<std::string_view>, ReadError> block();

    /// @return The next line; nothing at the end of the input.
    [[nodiscard]] std::expected<std::optional<InputLine>, ReadError> line();

    /// @param limit Reading ends once there are more bytes than this, so the result is longer then.
    /// @return Everything up to the end of the input.
    [[nodiscard]] std::expected<std::string, ReadError> all(
        std::size_t limit = std::numeric_limits<std::size_t>::max());

    /// @return Whether the end of the input was reached at least once.
    [[nodiscard]] bool hasEnded() const noexcept { return _hasEnded; }

  private:
    /// Appends the next block to the buffer, or notes the end of the input.
    [[nodiscard]] std::expected<void, ReadError> fill();

    /// Reads no more than the size allows.
    /// @return How many bytes were read into the @p size bytes at @p into, 0 at the end of the input.
    [[nodiscard]] std::expected<std::size_t, ReadError> read(char* into, std::size_t size);

    /// As read(), without looking at the size.
    [[nodiscard]] std::expected<std::size_t, ReadError> readSource(char* into, std::size_t size);

    std::variant<core::platform::NativeHandle, std::istream*> _source;
    std::function<bool()> const* _stop;
    std::optional<std::uintmax_t> _left; ///< How many bytes may still be read; nothing means all.
    bool _isSizeDoubtful = false;        ///< The size was given as 0. The first end that is found is the end.
    std::string _buffer;
    std::size_t _position = 0; ///< Where the part of the buffer starts that was not given out yet.
    bool _isAtEnd = false;     ///< The input has ended, but the caller was not told so yet.
    bool _hasEnded = false;    ///< The input has ended at least once.
};

/// Reads one line and takes nothing more from the input, so that the next reader gets what follows. That
/// makes it slow for pipes and terminals, which cannot give anything back.
/// @param input The handle to read.
/// @param stop Whether the command has to end soon.
/// @return The line with its line feed. At the end of the input the line feed can be missing, or all of it.
[[nodiscard]] std::expected<std::string, ReadError> readSingleLine(core::platform::NativeHandle input,
                                                                   std::function<bool()> const& stop);

} // namespace endo::commands
