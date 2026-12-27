// SPDX-License-Identifier: Apache-2.0
#include <commands/DetachedStreams.hpp>
#include <commands/SystemText.hpp>
#include <runtime/SessionHost.hpp>

namespace endo::runtime
{

SessionHost::SessionHost(Host& host): _host { &host }
{
    _errors.reserve(commands::CollectedErrorsLimit);
}

platform::WriteResult SessionHost::write(Stream stream, std::string_view text) noexcept
{
    auto const lock = std::scoped_lock { _mutex };
    if (_mode == Mode::Connected)
        return _host->write(stream, text);
    if (stream == Stream::Error)
        commands::appendErrors(_errors, text);
    return platform::WriteResult::Complete;
}

platform::WriteResult SessionHost::flush() noexcept
{
    auto const lock = std::scoped_lock { _mutex };
    return _mode == Mode::Connected ? _host->flush() : platform::WriteResult::Complete;
}

CtrlC SessionHost::takeInterrupt() noexcept
{
    auto const interrupt = _host->takeInterrupt();
    if (interrupt != CtrlC::NotPressed || _stop.isStopped == nullptr || !*_stop.isStopped)
        return interrupt;
    _stop.wasTold = true;
    return CtrlC::NotNeeded;
}

void SessionHost::setMode(Mode mode) noexcept
{
    _mode = mode;
    if (mode == Mode::Detached)
        _errors.clear();
}

std::string SessionHost::errors() const
{
    return commands::toValidUtf8(_errors);
}

} // namespace endo::runtime
