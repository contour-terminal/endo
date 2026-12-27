// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <chrono>
#include <functional>
#include <ranges>
#include <system_error>
#include <tuple>
#include <utility>

#include <runtime/Threads.hpp>

namespace endo::runtime
{

namespace
{
    /// How long to wait between two questions whether to give up.
    constexpr auto Patience = std::chrono::milliseconds { 20 };
} // namespace

bool hasMetBrokenLock(ThreadEnding const& ending) noexcept
{
    return ending.kind == EndingKind::Failure && ending.first == RuntimeModuleNumber
           && std::cmp_equal(ending.second, std::to_underlying(RuntimeCheck::LockBroken));
}

Threads::~Threads()
{
    {
        auto const lock = std::scoped_lock { _mutex };
        _isEnding = true;
        for (auto const& work: _works | std::views::values)
            work->isStopped = true;
    }
    _hasWork.notify_all();
    // Waits for each of them.
    _threads.clear();
}

void Threads::provideWorkers(MakeWorker make)
{
    auto const lock = std::scoped_lock { _mutex };
    _make = std::move(make);
}

int32_t Threads::begin(ThreadFunction function)
{
    auto work = std::make_shared<Work>();
    work->function = std::make_shared<ThreadFunction const>(std::move(function));
    auto const lock = std::scoped_lock { _mutex };
    auto const number = _next++;
    _works.emplace(number, std::move(work));
    return number;
}

void Threads::startThread(std::size_t here)
{
    if (!_make || _idle + _starting + here >= waitingCalls() || _threads.size() >= _most)
        return;
    try
    {
        // It may run at once, but the mutex keeps it waiting until this is done.
        _threads.emplace_back([this] { run(); });
        ++_starting;
    }
    catch (std::system_error const&)
    {
        // Those that there are do it, or whoever waits.
        _most = _threads.size();
    }
}

void Threads::give(int32_t work, std::string argument)
{
    {
        auto const lock = std::scoped_lock { _mutex };
        auto& known = *_works.at(work);
        auto call = std::make_shared<Call>(Call { .argument = std::move(argument), .ending = std::nullopt });
        known.calls.push_back(call);
        known.waiting.push_back(std::move(call));
        // Whoever waits for the results runs one itself.
        startThread(known.isServed ? 0 : 1);
    }
    _hasWork.notify_one();
}

Threads::Started Threads::start(std::shared_ptr<Work> const& work)
{
    auto call = std::move(work->waiting.front());
    work->waiting.pop_front();
    ++work->running;
    auto argument = std::move(call->argument);
    return { .work = work, .call = std::move(call), .argument = std::move(argument) };
}

bool Threads::hasReason(Work const& work)
{
    return work.failure && (!hasMetBrokenLock(*work.failure) || work.running == 0);
}

void Threads::finish(Started const& started, ThreadEnding ending)
{
    auto& work = *started.work;
    --work.running;
    if (ending.kind != EndingKind::Returned)
    {
        // One that was stopped because of another says nothing, unless it is why that one met a broken lock.
        auto const isReason = work.failure && hasMetBrokenLock(*work.failure) && !hasMetBrokenLock(ending)
                              && ending.kind != EndingKind::Cancelled;
        if (!work.isStopped || isReason)
            work.failure = ending;
        work.isStopped = true;
    }
    started.call->ending = std::move(ending);
    _hasEnded.notify_all();
}

std::optional<ThreadEnding> Threads::runOne(std::shared_ptr<Work> const& work,
                                            RunHere const& runHere,
                                            std::unique_lock<std::mutex>& lock)
{
    auto const started = start(work);
    lock.unlock();
    auto ending = ThreadEnding {};
    try
    {
        ending = runHere(work->function, started.argument, work->isStopped);
    }
    catch (ThrownHere const& thrown)
    {
        lock.lock();
        auto const isLockBroken = [&] {
            return work->failure && hasMetBrokenLock(*work->failure);
        };
        auto const hasMetLock = thrown.reason == ThrownFor::BrokenLock;
        // Another call may have met the lock that this one broke.
        auto const isReason = thrown.reason == ThrownFor::Itself && (!work->failure || isLockBroken());
        finish(started,
               hasMetLock ? ThreadEnding { .kind = EndingKind::Failure,
                                           .first = RuntimeModuleNumber,
                                           .second = std::to_underlying(RuntimeCheck::LockBroken) }
                          : ThreadEnding { .kind = EndingKind::Cancelled });
        if (isReason)
            std::rethrow_exception(thrown.cause);
        if (isLockBroken())
            _hasEnded.wait(lock, [&] { return work->running == 0; });
        if (hasMetLock ? !isLockBroken() : work->failure.has_value())
            return work->failure;
        std::rethrow_exception(thrown.cause);
    }
    lock.lock();
    finish(started, std::move(ending));
    return std::nullopt;
}

std::shared_ptr<Threads::Work> Threads::waitingWork() const
{
    for (auto const& work: _works | std::views::values)
        if (!work->isStopped && !work->waiting.empty())
            return work;
    return nullptr;
}

std::size_t Threads::waitingCalls() const
{
    return std::ranges::fold_left(_works | std::views::values
                                      | std::views::transform([](std::shared_ptr<Work> const& work) {
                                            return work->isStopped ? std::size_t { 0 } : work->waiting.size();
                                        }),
                                  std::size_t { 0 },
                                  std::plus {});
}

void Threads::run()
{
    auto lock = std::unique_lock { _mutex };
    auto const make = _make;
    lock.unlock();
    auto const worker = make();
    lock.lock();
    --_starting;
    if (worker == nullptr)
    {
        // Another one could not either.
        _most = 0;
        ++_gone;
        _hasEnded.notify_all();
        return;
    }
    while (true)
    {
        ++_idle;
        _hasWork.wait(lock, [&] { return _isEnding || waitingWork() != nullptr; });
        --_idle;
        if (_isEnding)
            return;
        auto const started = start(waitingWork());
        lock.unlock();
        auto ending = worker->call(started.work->function, started.argument, started.work->isStopped);
        lock.lock();
        finish(started, std::move(ending));
    }
}

std::optional<ThreadEnding> Threads::take(int32_t work,
                                          RunHere const& runHere,
                                          std::function<bool()> const& isStopped)
{
    auto lock = std::unique_lock { _mutex };
    auto const known = _works.at(work);
    while (true)
    {
        if (hasReason(*known))
            return known->failure;
        if (auto& first = known->calls.front(); !known->failure && first->ending)
        {
            auto ending = *std::move(first->ending);
            known->calls.pop_front();
            return ending;
        }
        if (!known->failure && !known->waiting.empty())
        {
            if (auto failure = runOne(known, runHere, lock))
                return failure;
            continue;
        }
        _hasEnded.wait_for(lock, Patience);
        lock.unlock();
        if (isStopped())
            return std::nullopt;
        lock.lock();
    }
}

std::optional<ThreadEnding> Threads::waitForFewer(int32_t work,
                                                  std::size_t limit,
                                                  RunHere const& runHere,
                                                  std::function<bool()> const& isStopped)
{
    auto lock = std::unique_lock { _mutex };
    auto const known = _works.at(work);
    known->isServed = true;
    if (_gone == 0)
        _most = std::max(_most, limit);
    while (true)
    {
        if (hasReason(*known))
            return known->failure;
        std::erase_if(known->calls,
                      [](std::shared_ptr<Call> const& call) { return call->ending.has_value(); });
        startThread(0);
        if (!known->failure && !known->waiting.empty() && _threads.size() == _gone)
        {
            if (auto failure = runOne(known, runHere, lock))
                return failure;
            continue;
        }
        if (!known->failure && known->calls.size() < limit)
            return ThreadEnding {};
        _hasEnded.wait_for(lock, Patience);
        lock.unlock();
        if (isStopped())
            return std::nullopt;
        lock.lock();
    }
}

void Threads::end(int32_t work, RunHere const& runHere)
{
    auto lock = std::unique_lock { _mutex };
    auto const found = _works.find(work);
    if (found == _works.end())
        return;
    auto const known = found->second;
    known->isStopped = true;
    // From here on, no thread starts one of them.
    while (runHere && !known->waiting.empty())
        std::ignore = runOne(known, runHere, lock);
    _hasEnded.wait(lock, [&] { return known->running == 0; });
    _works.erase(work);
}

std::size_t Threads::count() const
{
    auto const lock = std::scoped_lock { _mutex };
    return _threads.size();
}

} // namespace endo::runtime
