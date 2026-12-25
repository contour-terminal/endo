// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include <runtime/Host.hpp>

namespace endo::runtime
{

/// The host as the programs of a session see it: the one that the session was created with. While a function
/// is called that the session keeps, nothing gets out: its output is dropped and its errors are collected.
class SessionHost final: public Host
{
  public:
    /// Where the texts of a program go.
    enum class Mode : uint8_t
    {
        Connected, ///< To the host.
        Detached,  ///< Nowhere, and errors are collected.
    };

    /// @param host The host; must outlive this object.
    explicit SessionHost(Host& host);

    [[nodiscard]] platform::WriteResult write(Stream stream, std::string_view text) noexcept override;
    [[nodiscard]] platform::WriteResult flush() noexcept override;

    /// Only for the thread of the session. The others may be called on any thread.
    [[nodiscard]] CtrlC takeInterrupt() noexcept override;

    /// What a call for threads that runs here is stopped with.
    struct Stop
    {
        std::atomic<bool> const* isStopped =
            nullptr;          ///< See ThreadWorker::call(); null outside of such calls.
        bool hasTold = false; ///< Whether takeInterrupt() has said so.
    };

    /// Lets takeInterrupt() answer once as after Ctrl-C when such a call is to stop.
    /// @param stop What to look at from now on.
    /// @return What it was before.
    Stop exchangeStop(Stop stop) noexcept { return std::exchange(_stop, stop); }

    /// @return Where texts go at present.
    [[nodiscard]] Mode mode() const noexcept { return _mode; }

    /// Changes where texts go.
    /// @param mode Where to. Detached starts with no errors.
    void setMode(Mode mode) noexcept;

    /// @return The errors since the last time that the mode became Detached, as valid UTF-8.
    [[nodiscard]] std::string errors() const;

  private:
    Host* _host; ///< Never null.
    /// Held while the host is used: the threads that the programs start print here, too.
    std::mutex _mutex;
    Mode _mode = Mode::Connected;
    Stop _stop;
    std::string _errors; ///< Has room for all it may hold from the start, so that write() cannot fail.
};

} // namespace endo::runtime
