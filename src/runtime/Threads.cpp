// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <chrono>
#include <functional>
#include <ranges>
#include <system_error>
#include <utility>

#include <runtime/Threads.hpp>

namespace endo::runtime
{

namespace
{
    /// How long to wait between two questions whether to give up.
    constexpr auto Patience = std::chrono::milliseconds { 20 };
} // namespace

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

void Threads::give(int32_t work, std::string argument)
{
    {
        auto const lock = std::scoped_lock { _mutex };
        auto& known = *_works.at(work);
        known.arguments.push_back(std::move(argument));
        known.endings.emplace_back();
        // Whoever waits runs one itself.
        if (_make && _idle + _starting + 1 < waitingCalls() && _threads.size() < _most)
            try
            {
                // Counted first, as it may run at once. The mutex keeps it waiting until this is done.
                _threads.emplace_back([this] { run(); });
                ++_starting;
            }
            catch (std::system_error const&)
            {
                // Those that there are do it, or whoever waits.
                _most = _threads.size();
            }
    }
    _hasWork.notify_one();
}

Threads::Started Threads::start(std::shared_ptr<Work> const& work)
{
    auto const index = work->started++;
    ++work->running;
    return { .work = work, .index = index, .argument = std::move(work->arguments[index]) };
}

void Threads::finish(Started const& call, ThreadEnding ending)
{
    auto& work = *call.work;
    --work.running;
    if (ending.kind != EndingKind::Returned && !work.failure)
    {
        // One that was stopped because of another says nothing.
        if (!work.isStopped)
            work.failure = ending;
        work.isStopped = true;
    }
    work.endings[call.index] = std::move(ending);
    _hasEnded.notify_all();
}

std::shared_ptr<Threads::Work> Threads::waitingWork() const
{
    for (auto const& work: _works | std::views::values)
        if (!work->isStopped && work->started < work->arguments.size())
            return work;
    return nullptr;
}

std::size_t Threads::waitingCalls() const
{
    return std::ranges::fold_left(_works | std::views::values
                                      | std::views::transform([](std::shared_ptr<Work> const& work) {
                                            return work->arguments.size() - work->started;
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
        return;
    }
    while (true)
    {
        ++_idle;
        _hasWork.wait(lock, [&] { return _isEnding || waitingWork() != nullptr; });
        --_idle;
        if (_isEnding)
            return;
        auto const call = start(waitingWork());
        lock.unlock();
        auto ending = worker->call(call.work->function, call.argument, call.work->isStopped);
        lock.lock();
        finish(call, std::move(ending));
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
        if (known->failure)
            return known->failure;
        if (auto& ending = known->endings.at(known->taken))
        {
            ++known->taken;
            return std::exchange(ending, ThreadEnding {});
        }
        if (known->started < known->arguments.size())
        {
            auto const call = start(known);
            lock.unlock();
            auto ending = ThreadEnding {};
            try
            {
                ending = runHere(known->function, call.argument, known->isStopped);
            }
            catch (...)
            {
                lock.lock();
                auto const failure = known->failure;
                finish(call, { .kind = EndingKind::Cancelled });
                if (failure)
                    return failure;
                throw;
            }
            lock.lock();
            finish(call, std::move(ending));
            continue;
        }
        _hasEnded.wait_for(lock, Patience);
        lock.unlock();
        if (isStopped())
            return std::nullopt;
        lock.lock();
    }
}

void Threads::end(int32_t work)
{
    auto lock = std::unique_lock { _mutex };
    auto const found = _works.find(work);
    if (found == _works.end())
        return;
    auto const known = found->second;
    known->isStopped = true;
    _hasEnded.wait(lock, [&] { return known->running == 0; });
    _works.erase(work);
}

std::size_t Threads::count() const
{
    auto const lock = std::scoped_lock { _mutex };
    return _threads.size();
}

} // namespace endo::runtime
