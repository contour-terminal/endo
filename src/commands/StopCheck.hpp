// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <functional>

namespace endo::commands
{

/// Asks whether a command has to end, from a loop whose rounds are too short to ask in each: it asks in the
/// first round and then in every @ref Interval -th.
class StopCheck
{
  public:
    /// How many rounds pass between two questions.
    static constexpr std::size_t Interval = 256;

    /// @param stop Whether the command has to end soon. Must outlive this object.
    explicit StopCheck(std::function<bool()> const& stop) noexcept: _stop { &stop } {}

    /// Counts a round.
    /// @return Whether the command has to end. Once it has to, that stays so.
    [[nodiscard]] bool operator()()
    {
        if (!_isStopped && _round++ % Interval == 0)
            _isStopped = (*_stop)();
        return _isStopped;
    }

    /// @return Whether a round was told to end.
    [[nodiscard]] bool isStopped() const noexcept { return _isStopped; }

  private:
    std::function<bool()> const* _stop;
    std::size_t _round = 0;
    bool _isStopped = false;
};

} // namespace endo::commands
