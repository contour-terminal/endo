// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Clock.hpp>
#include <core/Random.hpp>
#include <core/platform/Clock.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <random>

#include <runtime/natives/Calendar.hpp>

namespace endo::runtime::natives
{

/// Asks whether to stop, because Ctrl-C was pressed. Whoever gets `true` stops and does not ask again.
using StopQuestion = std::function<bool()>;

/// Lets time pass.
class Pauser
{
  public:
    Pauser() = default;
    Pauser(Pauser const&) = delete;
    Pauser(Pauser&&) = delete;
    Pauser& operator=(Pauser const&) = delete;
    Pauser& operator=(Pauser&&) = delete;
    virtual ~Pauser() = default;

    /// Waits about so long.
    /// @param duration How long.
    virtual void pause(std::chrono::milliseconds duration) = 0;
};

/// Lets the thread sleep.
class ThreadPauser final: public Pauser
{
  public:
    void pause(std::chrono::milliseconds duration) override;
};

/// How a wait ended.
enum class WaitEnd : uint8_t
{
    Elapsed, ///< The time is over.
    Stopped, ///< The answer to the question was to stop.
};

/// `sleep`, `DateTime.now`, and the clock behind `time`.
class Clock
{
  public:
    /// @param steady Measures times; must outlive this object.
    /// @param wall Knows the date; must outlive this object.
    /// @param pauser Lets time pass; must outlive this object.
    Clock(core::IClock const& steady, core::platform::WallClockRef wall, Pauser& pauser) noexcept:
        _steady { &steady }, _wall { wall }, _pauser { &pauser }
    {
    }

    /// @return The current time.
    [[nodiscard]] DateTime now() const;

    /// @return The start of a measurement, for millisecondsSince().
    [[nodiscard]] core::SteadyTimePoint mark() const noexcept { return _steady->now(); }

    /// @param start What mark() returned.
    /// @return The whole milliseconds since then, never negative.
    [[nodiscard]] int64_t millisecondsSince(core::SteadyTimePoint start) const;

    /// Waits at least so long.
    /// @param milliseconds How long; 0 and less do not wait.
    /// @param stop Is asked again and again while it waits.
    /// @return Whether the time is over or the wait was stopped.
    [[nodiscard]] WaitEnd sleep(int64_t milliseconds, StopQuestion const& stop) const;

  private:
    core::IClock const* _steady;        ///< Never null.
    core::platform::WallClockRef _wall; ///< For now().
    Pauser* _pauser;                    ///< Never null.
};

/// `rand`. Not for secrets.
class RandomNumbers
{
  public:
    /// @param source Gives the start of the sequence; only used here.
    explicit RandomNumbers(core::IRandom& source);

    /// @param first One end.
    /// @param last The other end; may be below @p first.
    /// @return A number between both, which are included, all equally likely.
    [[nodiscard]] int64_t between(int64_t first, int64_t last);

  private:
    std::mt19937_64 _engine; ///< The sequence.
};

} // namespace endo::runtime::natives
