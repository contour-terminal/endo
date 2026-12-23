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

void SessionHost::write(Stream stream, std::string_view text) noexcept
{
    if (_mode == Mode::Connected)
        _host->write(stream, text);
    else if (stream == Stream::Error)
        commands::appendErrors(_errors, text);
}

void SessionHost::flush() noexcept
{
    if (_mode == Mode::Connected)
        _host->flush();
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
