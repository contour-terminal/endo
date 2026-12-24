// SPDX-License-Identifier: Apache-2.0
#include <core/platform/Types.hpp>

#include <algorithm>
#include <chrono>
#include <ranges>
#include <utility>

#include <debugger/ProgramOutput.hpp>
#include <frontend/Utf8.hpp>
#include <platform/Streams.hpp>

namespace endo::debugger
{

namespace
{
    /// How often a thread that waits for output looks whether it is to end.
    constexpr auto LookInterval = std::chrono::milliseconds { 100 };

    /// What one read takes at most.
    constexpr auto ChunkSize = std::size_t { 16 } * 1024;

    /// How many reads at most follow each other: more than a pipe holds.
    constexpr auto MostChunks = 16;

    /// How many bytes a character has that starts with @p lead; 1 for a byte that starts none.
    constexpr std::size_t lengthBy(char lead) noexcept
    {
        auto const byte = static_cast<uint8_t>(lead);
        if (byte >= 0b1111'0000)
            return 4;
        if (byte >= 0b1110'0000)
            return 3;
        return byte >= 0b1100'0000 ? 2 : 1;
    }

    /// Whether @p text is the start of one character that more bytes could complete.
    bool isStartOfCharacter(std::string_view text) noexcept
    {
        return text.size() < lengthBy(text.front())
               && std::ranges::all_of(
                   text.substr(1),
                   [](char byte) { return (static_cast<uint8_t>(byte) & 0b1100'0000) == 0b1000'0000; });
    }

    constexpr auto Replacement = std::string_view { "\uFFFD" };

    OutputKind kindOf(runtime::Stream stream) noexcept
    {
        return stream == runtime::Stream::Error ? OutputKind::Errors : OutputKind::Output;
    }
} // namespace

std::string TextDecoder::decode(std::string_view bytes)
{
    auto const all = std::exchange(_kept, {}).append(bytes);
    auto text = std::string {};
    text.reserve(all.size());
    for (auto rest = std::string_view { all }; !rest.empty();)
    {
        auto const [value, length] = frontend::firstCharacterOf(rest);
        auto const isInvalid = value == frontend::ReplacementCharacter && length == 1;
        if (isInvalid && isStartOfCharacter(rest))
        {
            _kept = rest;
            break;
        }
        text += isInvalid ? Replacement : rest.substr(0, length);
        rest.remove_prefix(length);
    }
    return text;
}

std::string TextDecoder::finish()
{
    return std::exchange(_kept, {}).empty() ? std::string {} : std::string { Replacement };
}

std::expected<std::unique_ptr<ProgramOutput>, std::string> ProgramOutput::create(IDebugEvents& events)
{
    auto input = platform::createPipe();
    auto output = platform::createPipe();
    auto errors = platform::createPipe();
    if (!input || !output || !errors)
        return std::unexpected { std::string { "cannot create pipes for the output of commands" } };
    // Whoever reads finds the end.
    (*input)->closeWriter();
    auto all = std::unique_ptr<ProgramOutput> { new ProgramOutput {
        events, *std::move(input), *std::move(output), *std::move(errors) } };
    all->startPumps();
    return all;
}

ProgramOutput::ProgramOutput(IDebugEvents& events,
                             std::unique_ptr<platform::Pipe> input,
                             std::unique_ptr<platform::Pipe> output,
                             std::unique_ptr<platform::Pipe> errors):
    _events { &events },
    _input { std::move(input) },
    _channels { Channel { .kind = OutputKind::Output, .pipe = std::move(output), .decoder = {} },
                Channel { .kind = OutputKind::Errors, .pipe = std::move(errors), .decoder = {} } }
{
}

void ProgramOutput::startPumps()
{
    for (auto const& [thread, channel]: std::views::zip(_pumps, _channels))
        thread = std::thread { [this, &channel] { pump(channel); } };
}

ProgramOutput::~ProgramOutput()
{
    _isOver = true;
    for (auto& thread: _pumps)
        if (thread.joinable())
            thread.join();
}

commands::StandardHandles ProgramOutput::streams() const noexcept
{
    return { .input = _input->reader(),
             .output = _channels[0].pipe->writer(),
             .errors = _channels[1].pipe->writer() };
}

ProgramOutput::Turn::Turn(ProgramOutput& output): _lock { output._mutex, std::defer_lock }
{
    ++output._waiting;
    _lock.lock();
    --output._waiting;
    output._waiting.notify_all();
}

platform::WriteResult ProgramOutput::write(runtime::Stream stream, std::string_view text) noexcept
{
    auto const turn = Turn { *this };
    drain();
    auto decoder = TextDecoder {};
    if (auto const whole = decoder.decode(text) + decoder.finish(); !whole.empty() && !_hasEnded)
        _events->onOutput(kindOf(stream), whole);
    return platform::WriteResult::Complete;
}

platform::WriteResult ProgramOutput::flush() noexcept
{
    return platform::WriteResult::Complete;
}

runtime::CtrlC ProgramOutput::takeInterrupt() noexcept
{
    // Only the program's thread asks.
    auto const ending = _ending.load();
    if (_asking == Asking::Debugger)
        return ending != Ending::NotAsked ? runtime::CtrlC::Pressed : runtime::CtrlC::NotPressed;
    auto const isPressed =
        ending == Ending::AtOnce || (ending == Ending::WithCleanup && !std::exchange(_isPressSeen, true));
    return isPressed ? runtime::CtrlC::Pressed : runtime::CtrlC::NotPressed;
}

void ProgramOutput::interrupt(Ending ending) noexcept
{
    auto known = _ending.load();
    while (known < ending && !_ending.compare_exchange_weak(known, ending))
        ;
}

void ProgramOutput::tell(Stop const& stop) noexcept
{
    auto const turn = Turn { *this };
    drain();
    _events->onStopped(stop);
}

void ProgramOutput::tell(std::string_view text) noexcept
{
    auto const turn = Turn { *this };
    drain();
    if (!_hasEnded)
        _events->onOutput(OutputKind::Debugger, text);
}

void ProgramOutput::tell(ProgramEnd const& end) noexcept
{
    auto const turn = Turn { *this };
    drain();
    for (auto& channel: _channels)
        if (auto const rest = channel.decoder.finish(); !rest.empty())
            _events->onOutput(channel.kind, rest);
    _hasEnded = true;
    _events->onEnded(end);
}

void ProgramOutput::drain() noexcept
{
    auto bytes = std::array<char, ChunkSize> {};
    for (auto& channel: _channels)
        // One that writes without end in the background does not hold up the others.
        for ([[maybe_unused]] auto const chunk: std::views::iota(0, MostChunks))
        {
            auto const count = platform::readAvailable(channel.pipe->reader(), bytes);
            if (count == 0)
                break;
            auto const text = channel.decoder.decode(std::string_view { bytes.data(), count });
            if (!text.empty() && !_hasEnded)
                _events->onOutput(channel.kind, text);
        }
}

void ProgramOutput::pump(Channel& channel) noexcept
{
    while (!_isOver)
        switch (platform::waitForInput(channel.pipe->reader(), LookInterval))
        {
            case platform::InputState::Waiting: break;
            case platform::InputState::Ready: {
                while (auto const waiting = _waiting.load())
                    _waiting.wait(waiting);
                auto const lock = std::scoped_lock { _mutex };
                drain();
                break;
            }
            case platform::InputState::Failed: return;
        }
}

} // namespace endo::debugger
