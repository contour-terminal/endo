// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace endo::engine
{

/// Says something once if what the user waits for takes long. Lives as long as that.
class SlowNotice
{
  public:
    /// @param delay When to say it.
    /// @param tell Says it. Runs in another thread, never after this object is gone, and must not throw.
    SlowNotice(std::chrono::milliseconds delay, std::function<void()> tell):
        _thread { [this, delay, say = std::move(tell)] {
            auto lock = std::unique_lock { _mutex };
            if (!_hasEnded.wait_for(lock, delay, [this] { return _isOver; }))
                say();
        } }
    {
    }

    ~SlowNotice()
    {
        {
            auto const lock = std::scoped_lock { _mutex };
            _isOver = true;
        }
        _hasEnded.notify_all();
        _thread.join();
    }

    SlowNotice(SlowNotice const&) = delete;
    SlowNotice(SlowNotice&&) = delete;
    SlowNotice& operator=(SlowNotice const&) = delete;
    SlowNotice& operator=(SlowNotice&&) = delete;

  private:
    std::mutex _mutex;
    std::condition_variable _hasEnded;
    bool _isOver = false; ///< Guarded by the mutex.
    std::thread _thread;  ///< The last one, since it uses the others.
};

} // namespace endo::engine
