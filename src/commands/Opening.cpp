// SPDX-License-Identifier: Apache-2.0
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>

#include <commands/Opening.hpp>

namespace endo::commands
{

namespace
{
    using Result = std::expected<core::platform::NativeHandle, core::platform::PlatformError>;

    /// How often to ask whether to give up.
    constexpr auto StopInterval = std::chrono::milliseconds { 50 };

    /// What the thread and whoever waits for it share.
    struct Opening
    {
        std::mutex mutex;                 ///< Guards the others.
        std::condition_variable hasEnded; ///< The result is there.
        std::optional<Result> result;     ///< The file, or why there is none.
        bool isAbandoned = false;         ///< Nobody waits for it any more.
    };

    void openInThread(std::shared_ptr<Opening> const& opening,
                      platform::ProcessManager& processes,
                      std::filesystem::path const& path,
                      int flags)
    {
        auto const result = processes.openFile(path, flags);
        auto const lock = std::scoped_lock { opening->mutex };
        if (!opening->isAbandoned)
        {
            opening->result = result;
            opening->hasEnded.notify_all();
        }
        else if (result)
        {
            // Not through the ProcessManager, which nobody promises to be there by now.
            core::platform::platformClose(*result);
        }
    }
} // namespace

std::optional<Result> openUnlessStopped(platform::ProcessManager& processes,
                                        std::filesystem::path const& path,
                                        int flags,
                                        std::function<bool()> const& stop)
{
    auto const opening = std::make_shared<Opening>();
    auto thread = std::thread {};
    try
    {
        thread = std::thread { openInThread, opening, std::ref(processes), path, flags };
    }
    catch (std::system_error const&)
    {
        // Without a thread it cannot be stopped, but most files open at once.
        return processes.openFile(path, flags);
    }

    auto lock = std::unique_lock { opening->mutex };
    while (!opening->hasEnded.wait_for(lock, StopInterval, [&] { return opening->result.has_value(); }))
    {
        lock.unlock();
        auto const mustStop = stop();
        lock.lock();
        // It can have ended while that was asked.
        if (!mustStop || opening->result)
            continue;
        opening->isAbandoned = true;
        thread.detach();
        return std::nullopt;
    }
    lock.unlock();
    thread.join();
    return opening->result;
}

} // namespace endo::commands
