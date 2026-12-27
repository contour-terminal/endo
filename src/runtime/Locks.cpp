// SPDX-License-Identifier: Apache-2.0
#include <chrono>
#include <cstddef>
#include <ranges>
#include <utility>

#include <runtime/Locks.hpp>

namespace endo::runtime
{

namespace
{
    /// How long to wait between two questions whether to give up.
    constexpr auto Patience = std::chrono::milliseconds { 20 };
} // namespace

int64_t Locks::make(std::string content, uint32_t level)
{
    auto const guard = std::scoped_lock { _mutex };
    _locks.push_back({ .content = std::move(content), .level = level });
    return static_cast<int64_t>(_locks.size() - 1);
}

std::expected<std::string, LockRefusal> Locks::take(int64_t lock,
                                                    HeldLocks& held,
                                                    std::function<bool()> const& isStopped)
{
    auto const number = static_cast<std::size_t>(lock);
    auto guard = std::unique_lock { _mutex };
    auto const level = _locks.at(number).level;
    if (!held.locks.empty() && held.locks.back().level >= level)
        return std::unexpected { LockRefusal::WrongOrder };
    // Others can make locks meanwhile, so no reference to this one stays valid.
    while (_locks.at(number).state == State::Held)
    {
        _isFree.wait_for(guard, Patience);
        guard.unlock();
        if (isStopped())
            return std::unexpected { LockRefusal::Stopped };
        guard.lock();
    }
    auto& known = _locks.at(number);
    if (known.state == State::Broken)
    {
        held.hasMetBroken = true;
        return std::unexpected { LockRefusal::Broken };
    }
    held.locks.push_back({ .lock = lock, .level = level });
    known.state = State::Held;
    return known.content;
}

void Locks::leave(int64_t lock, HeldLocks& held)
{
    {
        auto const guard = std::scoped_lock { _mutex };
        _locks.at(static_cast<std::size_t>(lock)).state = State::Free;
        held.locks.pop_back();
    }
    _isFree.notify_all();
}

void Locks::change(int64_t lock, HeldLocks& held, std::string content)
{
    {
        auto const guard = std::scoped_lock { _mutex };
        _locks.at(static_cast<std::size_t>(lock)).content = std::move(content);
    }
    leave(lock, held);
}

void Locks::breakFrom(HeldLocks& held, std::size_t from)
{
    if (held.locks.size() <= from)
        return;
    {
        auto const guard = std::scoped_lock { _mutex };
        for (auto const& each: held.locks | std::views::drop(from))
            _locks.at(static_cast<std::size_t>(each.lock)).state = State::Broken;
        held.locks.resize(from);
    }
    _isFree.notify_all();
}

} // namespace endo::runtime
