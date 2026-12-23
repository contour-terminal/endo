// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <chrono>
#include <system_error>
#include <tuple>
#include <utility>

#include <commands/DetachedStreams.hpp>
#include <commands/SystemText.hpp>
#include <platform/PosixCompat.hpp>
#include <platform/Streams.hpp>

namespace endo::commands
{

namespace
{
    /// How long a wait for errors takes at most until it is asked again whether the command has ended.
    constexpr auto CollectInterval = std::chrono::milliseconds { 50 };
} // namespace

void appendErrors(std::string& errors, std::string_view text)
{
    errors += text.substr(0, CollectedErrorsLimit - errors.size());
}

std::expected<std::unique_ptr<DetachedStreams>, std::string> DetachedStreams::open(
    platform::ProcessManager& processes)
{
    auto pipe = platform::createPipe();
    if (!pipe)
        return std::unexpected(std::string { core::platform::toString(pipe.error()) });
    auto const nullDevice = processes.openFile("/dev/null", O_RDWR);
    if (!nullDevice)
        return std::unexpected(std::string { core::platform::toString(nullDevice.error()) });
    auto streams =
        std::unique_ptr<DetachedStreams> { new DetachedStreams { processes, *nullDevice, *std::move(pipe) } };
    streams->_errors.reserve(CollectedErrorsLimit);
    try
    {
        streams->_collector = std::thread { [own = streams.get()] { own->collect(); } };
    }
    catch (std::system_error const& error)
    {
        return std::unexpected(toValidUtf8(error.code().message()));
    }
    return streams;
}

DetachedStreams::DetachedStreams(platform::ProcessManager& processes,
                                 core::platform::NativeHandle nullDevice,
                                 std::unique_ptr<platform::Pipe> pipe) noexcept:
    _processes { &processes }, _nullDevice { nullDevice }, _pipe { std::move(pipe) }
{
}

DetachedStreams::~DetachedStreams()
{
    std::ignore = finish();
    _processes->closeHandle(_nullDevice);
}

StandardHandles DetachedStreams::handles() const noexcept
{
    return { .input = _nullDevice, .output = _nullDevice, .errors = _pipe->writer() };
}

std::string DetachedStreams::finish()
{
    _pipe->closeWriter();
    _hasEnded = true;
    if (_collector.joinable())
        _collector.join();
    return std::exchange(_errors, {});
}

void DetachedStreams::collect()
{
    // Reads on when there is enough: the command must not wait for room in the pipe.
    auto buffer = std::array<char, 1024> {};
    while (true)
    {
        // Asked first: what the command wrote before its end is then in the pipe already.
        auto const hasEnded = _hasEnded.load();
        if (hasEnded && _errors.size() == CollectedErrorsLimit)
            return;
        auto const state = platform::waitForInput(_pipe->reader(),
                                                  hasEnded ? std::chrono::milliseconds {} : CollectInterval);
        if (state == platform::InputState::Failed || (state == platform::InputState::Waiting && hasEnded))
            return;
        if (state == platform::InputState::Waiting)
            continue;
        auto const count = core::platform::platformRead(_pipe->reader(), buffer.data(), buffer.size());
        if (count <= 0)
            return;
        appendErrors(_errors, std::string_view { buffer.data(), static_cast<std::size_t>(count) });
    }
}

} // namespace endo::commands
