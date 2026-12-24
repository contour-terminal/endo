// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/ProcessHost.hpp>

#include <core/platform/SignalHandler.hpp>
#include <core/platform/Types.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <tuple>
#include <utility>

namespace endo::engine
{

namespace
{
    /// How many bytes of output are kept at most.
    constexpr auto MostKept = std::size_t { 64 } * 1024;

    /// Whether Ctrl-C was pressed and nobody has asked yet. Set by a handler of signals, so it is global.
    constinit std::atomic<bool> wasPressed = false;

    /// The handler of Ctrl-C while programs run.
    void noteInterrupt(int signal)
    {
        // Windows forgets the handler with each press.
        std::ignore = std::signal(signal, noteInterrupt);
        wasPressed = true;
    }

#if !defined(_WIN32)
    /// @return Whether this process ignores a signal. Only asks: to ignore it for a moment, to learn
    ///         what handled it before, would lose one that comes in that moment.
    bool isIgnored(int signal) noexcept
    {
        struct sigaction present {};
        return sigaction(signal, nullptr, &present) == 0 && present.sa_handler == SIG_IGN;
    }
#endif

    /// Notes Ctrl-C from now on.
    /// @param ignored What to do if this process ignores it.
    /// @return What handled it before.
    auto catchInterrupt(IgnoredInterrupt ignored) -> void (*)(int)
    {
#if defined(_WIN32)
        // Nobody can ask here, so it is noted at first in any case.
        auto* const before = std::signal(SIGINT, noteInterrupt);
        if (before == SIG_IGN && ignored == IgnoredInterrupt::StaysIgnored)
            std::ignore = std::signal(SIGINT, SIG_IGN);
        return before;
#else
        if (ignored == IgnoredInterrupt::StaysIgnored && isIgnored(SIGINT))
            return SIG_IGN;
        return std::signal(SIGINT, noteInterrupt);
#endif
    }

    /// Whether SIGHUP has come.
    constinit std::atomic<bool> isHungUp = false;

    /// When ClosingPatience ends, on the steady clock.
    constinit std::atomic<std::chrono::steady_clock::rep> closingDeadline = 0;

#if !defined(_WIN32)
    /// The handler of SIGHUP. Nothing that it calls takes a lock.
    void noteHangUp(int /*signal*/)
    {
        renewClosingPatience();
        isHungUp = true;
        wasPressed = true;
    }
#endif

    std::optional<core::platform::SignalClaim> claimInterrupt()
    {
#if defined(_WIN32)
        // SignalHandler watches the console, also for Ctrl-Break, and would stop that.
        return std::nullopt;
#else
        auto claim = core::platform::SignalClaim::acquire(std::array { SIGINT });
        return claim ? std::optional { *std::move(claim) } : std::nullopt;
#endif
    }
} // namespace

void notePress() noexcept
{
    wasPressed = true;
}

InterruptCatcher::InterruptCatcher(IgnoredInterrupt ignored):
    _claim { claimInterrupt() }, _before { catchInterrupt(ignored) }
{
}

InterruptCatcher::~InterruptCatcher()
{
    if (_before != SIG_ERR)
        std::ignore = std::signal(SIGINT, _before);
}

HangUpCatcher::HangUpCatcher()
{
#if !defined(_WIN32)
    if (heedsHangUp())
        std::ignore = std::signal(SIGHUP, noteHangUp);
#endif
}

HangUpCatcher::~HangUpCatcher()
{
#if !defined(_WIN32)
    if (heedsHangUp())
        std::ignore = std::signal(SIGHUP, SIG_DFL);
#endif
}

bool heedsHangUp() noexcept
{
#if defined(_WIN32)
    return false;
#else
    return !isIgnored(SIGHUP);
#endif
}

bool hasHungUp() noexcept
{
    return isHungUp;
}

void renewClosingPatience() noexcept
{
    closingDeadline = (std::chrono::steady_clock::now() + ClosingPatience).time_since_epoch().count();
}

void endByHangUp() noexcept
{
#if !defined(_WIN32)
    if (!heedsHangUp())
        return;
    std::ignore = std::signal(SIGHUP, SIG_DFL);
    // Whoever started this process can have blocked it.
    auto hangUp = sigset_t {};
    sigemptyset(&hangUp);
    sigaddset(&hangUp, SIGHUP);
    pthread_sigmask(SIG_UNBLOCK, &hangUp, nullptr);
    std::ignore = std::raise(SIGHUP);
#endif
}

ProcessHost::ProcessHost(commands::StandardHandles const& streams):
    _streams { streams }, _mostKept { core::platform::isTerminal(streams.output) ? 0 : MostKept }
{
    _kept.reserve(_mostKept);
}

ProcessHost::~ProcessHost()
{
    std::ignore = ProcessHost::flush();
}

platform::WriteResult ProcessHost::write(runtime::Stream stream, std::string_view text) noexcept
{
    if (stream == runtime::Stream::Error)
    {
        auto const output = flush();
        auto const errors = platform::writeAll(_streams.errors, text);
        return output == platform::WriteResult::Closed ? output : errors;
    }
    if (text.size() <= _mostKept - _kept.size())
    {
        _kept += text;
        return platform::WriteResult::Complete;
    }
    if (auto const result = flush(); result != platform::WriteResult::Complete)
        return result;
    if (text.size() > _mostKept)
        return platform::writeAll(_streams.output, text);
    _kept += text;
    return platform::WriteResult::Complete;
}

platform::WriteResult ProcessHost::flush() noexcept
{
    auto const result = platform::writeAll(_streams.output, _kept);
    _kept.clear();
    return result;
}

runtime::CtrlC ProcessHost::takeInterrupt() noexcept
{
    auto isPressed = wasPressed.exchange(false);
    // Only on Windows, see claimInterrupt().
    if (core::platform::SignalHandler::hasPendingSigint())
    {
        core::platform::SignalHandler::clearPendingSigint();
        isPressed = true;
    }
    if (isHungUp && std::chrono::steady_clock::now().time_since_epoch().count() >= closingDeadline)
        isPressed = true;
    return isPressed ? runtime::CtrlC::Pressed : runtime::CtrlC::NotPressed;
}

} // namespace endo::engine
