// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <isoline/api/Types.hpp>
#include <platform/LargeThread.hpp>
#include <runtime/RuntimeModule.hpp>

/// @file Threads.hpp
/// Runs functions of a program on other threads, see "Threads" in runtime.wat.
///
/// Each thread has a session of its own, with the same modules. What goes between them is bytes.

namespace endo::runtime
{

/// A function that goes to other threads.
struct ThreadFunction
{
    int32_t module = 0; ///< The number of its module.
    int32_t place = 0;  ///< Its number in there.
    std::string held;   ///< What it uses from outside, as `copied_out` in runtime.wat writes it.
};

/// How a call on another thread ended.
struct ThreadEnding
{
    EndingKind kind = EndingKind::Returned;     ///< How. Foreign for all that `enter` does not say.
    int32_t first = 0;                          ///< See `enter` in runtime.wat.
    int32_t second = 0;                         ///< The same.
    std::string result;                         ///< What it returned, as `copied_out` writes it.
    std::optional<isoline::api::TrapCode> trap; ///< The trap that stopped it, if one did.
    std::string complaint;                      ///< Why it could not run, which is a mistake of endo.
};

/// Why a call threw something on the thread that waits.
enum class ThrownFor : uint8_t
{
    Stop,   ///< It was stopped, since another one had failed.
    Itself, ///< It has the reason.
    /// It met a lock whose change was stopped in the middle. Another call may have the reason, and tells it
    /// only when it has cleaned up.
    BrokenLock,
};

/// What Threads::RunHere throws.
struct ThrownHere
{
    std::exception_ptr cause; ///< What the call threw.
    ThrownFor reason = ThrownFor::Stop;
};

/// @return Whether a call ended since it met such a lock.
[[nodiscard]] bool hasMetBrokenLock(ThreadEnding const& ending) noexcept;

/// What one thread runs calls with. It is made, used and destroyed by that thread.
class ThreadWorker
{
  public:
    ThreadWorker() = default;
    ThreadWorker(ThreadWorker const&) = delete;
    ThreadWorker(ThreadWorker&&) = delete;
    ThreadWorker& operator=(ThreadWorker const&) = delete;
    ThreadWorker& operator=(ThreadWorker&&) = delete;
    virtual ~ThreadWorker() = default;

    /// Calls a function.
    /// @param function The function.
    /// @param argument Its argument, as `copied_out` writes it.
    /// @param isStopped Becomes true once the call is to end as after Ctrl-C.
    /// @return How it ended.
    [[nodiscard]] virtual ThreadEnding call(std::shared_ptr<ThreadFunction const> const& function,
                                            std::string const& argument,
                                            std::atomic<bool> const& isStopped) = 0;
};

/// The threads of one session and what they do. Any thread may use it.
///
/// A work is the calls of one function. Whoever waits for a result runs calls of that work itself as long as
/// nobody else has started them. So a work ends also if all threads wait for works of their own, or if there
/// are none.
class Threads
{
  public:
    /// Makes what a new thread works with; null if that is not possible.
    using MakeWorker = std::function<std::unique_ptr<ThreadWorker>()>;

    /// Runs a call on the thread that waits, as ThreadWorker::call(). If the call does not return, it throws
    /// ThrownHere, whose cause goes to whoever waits, unless another call has the reason.
    using RunHere = std::function<ThreadEnding(std::shared_ptr<ThreadFunction const> const&,
                                               std::string const& argument,
                                               std::atomic<bool> const& isStopped)>;

    /// @param most How many threads there can be besides the one that uses the session.
    explicit Threads(std::size_t most): _most { most } {}

    Threads(Threads const&) = delete;
    Threads(Threads&&) = delete;
    Threads& operator=(Threads const&) = delete;
    Threads& operator=(Threads&&) = delete;

    /// Stops all calls and waits for them.
    ~Threads();

    /// Says how threads work. Until then, only those who wait do. Needed after the construction, since a
    /// session is there before the program whose modules a thread loads.
    /// @param make Makes what one works with, on that thread.
    void provideWorkers(MakeWorker make);

    /// Begins a work without calls.
    /// @param function What it calls.
    /// @return Its number.
    [[nodiscard]] int32_t begin(ThreadFunction function);

    /// Adds calls to a work that one thread makes one after the other. They count as one call here.
    /// @param work The number of the work.
    /// @param argument The arguments, as `copied_out` writes them.
    void give(int32_t work, std::string argument);

    /// Waits for the next result of a work, in the order of the calls. If one ended in another way than by
    /// returning, that is the result at once. Only one that met a broken lock is not told before the others
    /// have ended, as one of them may have the reason.
    /// @param work The number of the work.
    /// @param runHere Runs calls that nobody has started.
    /// @param isStopped Asked again and again whether to give up.
    /// @return The result; nothing if it gave up.
    [[nodiscard]] std::optional<ThreadEnding> take(int32_t work,
                                                   RunHere const& runHere,
                                                   std::function<bool()> const& isStopped);

    /// Waits until fewer calls of a work than a number have not ended, and forgets the results of those that
    /// have. For a work that goes on for long: whoever waits runs calls itself only if there is no thread.
    /// @param work The number of the work.
    /// @param limit The number, at least 1. There can be as many threads, even if the computer has fewer
    /// processors.
    /// @param runHere See take().
    /// @param isStopped See take().
    /// @return How the first call ended that did not return, or that all have; nothing if it gave up.
    [[nodiscard]] std::optional<ThreadEnding> waitForFewer(int32_t work,
                                                           std::size_t limit,
                                                           RunHere const& runHere,
                                                           std::function<bool()> const& isStopped);

    /// Stops the calls of a work and waits until none runs any more. Its number is free afterwards.
    /// @param work The number of the work.
    /// @param runHere If it is not empty, it runs the calls that nobody has started, stopped from the
    /// beginning: so
    ///                each closes the value that was handed over to it. Without it, they are forgotten.
    void end(int32_t work, RunHere const& runHere = {});

    /// @return How many threads there are.
    [[nodiscard]] std::size_t count() const;

  private:
    /// One call.
    struct Call
    {
        std::string argument;               ///< Its argument; empty once it has started.
        std::optional<ThreadEnding> ending; ///< How it ended.
    };

    /// The calls of one function.
    struct Work
    {
        std::shared_ptr<ThreadFunction const> function; ///< The function.
        std::deque<std::shared_ptr<Call>> calls;   ///< Those whose results nobody has taken, in their order.
        std::deque<std::shared_ptr<Call>> waiting; ///< Those of them that nobody has started.
        std::size_t running = 0;                   ///< How many have started and not ended.
        std::optional<ThreadEnding> failure;       ///< The first that did not return; see hasReason().
        std::atomic<bool> isStopped = false;       ///< See ThreadWorker::call().
        bool isServed = false; ///< Whether waitForFewer() is used: nobody waits for the result of a call.
    };

    /// A call that somebody has to run.
    struct Started
    {
        std::shared_ptr<Work> work;
        std::shared_ptr<Call> call;
        std::string argument;
    };

    /// Starts a call of a work that has one left. The mutex is locked.
    [[nodiscard]] static Started start(std::shared_ptr<Work> const& work);

    /// @return Whether the failure of a work can be told: not while another call may still have the reason
    /// for a broken lock. The mutex is locked.
    [[nodiscard]] static bool hasReason(Work const& work);

    /// Notes how a call ended. The mutex is locked.
    void finish(Started const& started, ThreadEnding ending);

    /// Runs a call of a work on this thread, which waits for it.
    /// @param lock Holds the mutex, but not while the call runs.
    /// @return A failure of another call that was there before this one threw; else nothing.
    [[nodiscard]] std::optional<ThreadEnding> runOne(std::shared_ptr<Work> const& work,
                                                     RunHere const& runHere,
                                                     std::unique_lock<std::mutex>& lock);

    /// Starts a thread if there are more calls than threads that wait for one. The mutex is locked.
    /// @param here How many calls whoever waits will run.
    void startThread(std::size_t here);

    /// @return A work with a call that nobody has started, or null. The mutex is locked.
    [[nodiscard]] std::shared_ptr<Work> waitingWork() const;

    /// @return How many calls of all works nobody has started. The mutex is locked.
    [[nodiscard]] std::size_t waitingCalls() const;

    /// What a thread does.
    void run();

    std::size_t _most;
    MakeWorker _make;
    mutable std::mutex _mutex;                       ///< Guards all that follows.
    std::condition_variable _hasWork;                ///< Threads wait for calls.
    std::condition_variable _hasEnded;               ///< Others wait for the end of one.
    std::map<int32_t, std::shared_ptr<Work>> _works; ///< By number.
    int32_t _next = 0;                               ///< The number of the next work.
    std::size_t _idle = 0;                           ///< How many threads wait for calls.
    std::size_t _gone = 0;                      ///< How many threads have ended, since they could do nothing.
    std::size_t _starting = 0;                  ///< How many threads make their workers.
    bool _isEnding = false;                     ///< Whether the threads are to end.
    std::deque<platform::LargeThread> _threads; ///< Last, as they use the others.
};

} // namespace endo::runtime
