// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <chrono>
#include <utility>

#include <commands/Reader.hpp>
#include <platform/Streams.hpp>

namespace endo::commands
{

namespace
{
    constexpr auto BlockSize = std::size_t { 64 } * 1024;

    /// How often a reader that waits for input asks whether the command has to end.
    constexpr auto StopInterval = std::chrono::milliseconds { 100 };

    /// @return How much to read of a file of this size. 0 may be wrong, and is harmless if it is not.
    [[nodiscard]] std::optional<std::uintmax_t> limitFor(std::optional<std::uintmax_t> size) noexcept
    {
        return size == 0 ? std::nullopt : size;
    }
} // namespace

LineReader::LineReader(core::platform::NativeHandle input, std::function<bool()> const& stop) noexcept:
    _source { input }, _stop { &stop }, _left { limitFor(platform::remainingSize(input)) }
{
}

LineReader::LineReader(std::istream& input,
                       std::function<bool()> const& stop,
                       std::optional<std::uintmax_t> size) noexcept:
    _source { &input }, _stop { &stop }, _left { limitFor(size) }
{
}

std::expected<std::optional<std::string_view>, ReadError> LineReader::block()
{
    if (_position == _buffer.size())
    {
        _buffer.clear();
        _position = 0;
        if (!_isAtEnd)
            if (auto const filled = fill(); !filled)
                return std::unexpected(filled.error());
        if (std::exchange(_isAtEnd, false))
            return std::nullopt;
    }
    return std::string_view { _buffer }.substr(std::exchange(_position, _buffer.size()));
}

std::expected<std::optional<InputLine>, ReadError> LineReader::line()
{
    auto searchFrom = _position;
    while (true)
    {
        if (auto const lineBreak = _buffer.find('\n', searchFrom); lineBreak != std::string::npos)
        {
            auto const start = std::exchange(_position, lineBreak + 1);
            return InputLine { .text = std::string_view { _buffer }.substr(start, lineBreak - start),
                               .end = LineEnd::LineBreak };
        }
        if (_isAtEnd)
        {
            if (_position < _buffer.size())
                return InputLine { .text = std::string_view { _buffer }.substr(
                                       std::exchange(_position, _buffer.size())) };
            _isAtEnd = false;
            return std::nullopt;
        }
        _buffer.erase(0, std::exchange(_position, 0));
        searchFrom = _buffer.size();
        if (auto const filled = fill(); !filled)
            return std::unexpected(filled.error());
    }
}

std::expected<std::string, ReadError> LineReader::all(std::size_t limit)
{
    auto result = std::string {};
    while (result.size() <= limit)
    {
        auto const next = block();
        if (!next)
            return std::unexpected(next.error());
        if (!*next)
            break;
        result += **next;
    }
    return result;
}

std::expected<void, ReadError> LineReader::fill()
{
    auto const oldSize = _buffer.size();
    _buffer.resize(oldSize + BlockSize);
    auto const count = read(_buffer.data() + oldSize, BlockSize);
    _buffer.resize(oldSize + count.value_or(0));
    if (!count)
        return std::unexpected(count.error());
    _isAtEnd = *count == 0;
    _hasEnded = _hasEnded || _isAtEnd;
    return {};
}

std::expected<std::size_t, ReadError> LineReader::read(char* into, std::size_t size)
{
    if ((*_stop)())
        return std::unexpected(ReadError::Stopped);
    if (!_left)
        return readSource(into, size);

    auto const allowed = static_cast<std::size_t>(std::min<std::uintmax_t>(size, *_left));
    if (allowed == 0)
        return 0;
    auto const count = readSource(into, allowed);
    if (count)
        *_left -= *count;
    return count;
}

std::expected<std::size_t, ReadError> LineReader::readSource(char* into, std::size_t size)
{
    if (auto* const* const stream = std::get_if<std::istream*>(&_source))
    {
        // Reading up to the end set the flags for it, but the file may have grown.
        if (!(*stream)->bad())
            (*stream)->clear();
        (*stream)->read(into, static_cast<std::streamsize>(size));
        if ((*stream)->bad())
            return std::unexpected(ReadError::Failed);
        return static_cast<std::size_t>((*stream)->gcount());
    }

    auto const input = std::get<core::platform::NativeHandle>(_source);
    auto state = platform::waitForInput(input, StopInterval);
    while (state == platform::InputState::Waiting)
    {
        if ((*_stop)())
            return std::unexpected(ReadError::Stopped);
        state = platform::waitForInput(input, StopInterval);
    }
    if (state == platform::InputState::Failed)
        return std::unexpected(ReadError::Failed);

    auto const count = core::platform::platformRead(input, into, size);
    if (count < 0)
        return std::unexpected(ReadError::Failed);
    // On Windows, Ctrl-C ends a read from the terminal as if the input had ended.
    if (count == 0 && (*_stop)())
        return std::unexpected(ReadError::Stopped);
    return static_cast<std::size_t>(count);
}

} // namespace endo::commands
