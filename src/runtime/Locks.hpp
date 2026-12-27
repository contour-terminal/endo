// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <condition_variable>
#include <cstdint>
#include <expected>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

/// @file Locks.hpp
/// The locks of a program, see "Locks" in runtime.wat. Each thread has a store of its own, so what a lock
/// guards is kept here, as bytes.

namespace endo::runtime
{

/// Why a lock cannot be taken.
enum class LockRefusal : uint8_t
{
    Broken = 1,     ///< A change to it was stopped in the middle.
    WrongOrder = 2, ///< The thread holds a lock whose level is not lower. Threads could wait for each other.
    Stopped = 3,    ///< The one who waited gave up.
};

/// The locks that one thread holds, in the order in which it took them.
struct HeldLocks
{
    /// One of them.
    struct Held
    {
        int64_t lock = 0;   ///< Its number.
        uint32_t level = 0; ///< Its level.
    };

    std::vector<Held> locks;   ///< Their levels ascend.
    bool hasMetBroken = false; ///< Whether the thread was refused one that is broken, in its current call.
};

/// The locks that the threads of a program share. Any thread may use it.
class Locks
{
  public:
    Locks() = default;
    Locks(Locks const&) = delete;
    Locks(Locks&&) = delete;
    Locks& operator=(Locks const&) = delete;
    Locks& operator=(Locks&&) = delete;
    ~Locks() = default;

    /// Makes a lock that nobody holds.
    /// @param content What it guards.
    /// @param level Its level.
    /// @return Its number.
    [[nodiscard]] int64_t make(std::string content, uint32_t level);

    /// Waits until nobody holds a lock, and takes it.
    /// @param lock Its number, which make() has given.
    /// @param held What the thread holds. Has this lock as well afterwards.
    /// @param isStopped Asked again and again whether to give up.
    /// @return What it guards; or why the thread does not have it.
    [[nodiscard]] std::expected<std::string, LockRefusal> take(int64_t lock,
                                                               HeldLocks& held,
                                                               std::function<bool()> const& isStopped);

    /// Gives a lock back whose content has not changed.
    /// @param lock The one that was taken last.
    /// @param held What the thread holds.
    void leave(int64_t lock, HeldLocks& held);

    /// Gives a lock back.
    /// @param lock The one that was taken last.
    /// @param held What the thread holds.
    /// @param content What it guards from now on.
    void change(int64_t lock, HeldLocks& held, std::string content);

    /// Gives back all locks that a thread holds, after something has stopped it in the middle. Nobody can
    /// take them any more, since what they guard can be half changed.
    /// @param held What the thread holds; empty afterwards.
    /// @param from How many of them it keeps.
    void breakFrom(HeldLocks& held, std::size_t from = 0);

  private:
    enum class State : uint8_t
    {
        Free,
        Held,
        Broken,
    };

    struct Lock
    {
        std::string content;
        uint32_t level = 0;
        State state = State::Free;
    };

    std::mutex _mutex;               ///< Guards all locks, for a moment only.
    std::condition_variable _isFree; ///< One of them was given back.
    std::vector<Lock> _locks;        ///< By number.
};

} // namespace endo::runtime
