// SPDX-License-Identifier: Apache-2.0
#include <tuple>

#include <runtime/Interrupts.hpp>

namespace endo::runtime
{

InterruptAnswer Interrupts::answer(InterruptPhase phase) noexcept
{
    auto const pressed = answerCtrlC(phase);
    return pressed != InterruptAnswer::GoOn ? pressed : answerReader(phase);
}

InterruptAnswer Interrupts::answerReader(InterruptPhase phase) noexcept
{
    if (_reader != Reader::Gone)
        return InterruptAnswer::GoOn;

    switch (phase)
    {
        case InterruptPhase::Running:
            // Stays so until the program is really ending: what asked may have finished anyway.
            _stopReason = StopReason::NobodyReads;
            return InterruptAnswer::Cancel;
        case InterruptPhase::UnwindingStart: _reader = Reader::Done; return InterruptAnswer::GoOn;
        case InterruptPhase::Cleanup: break;
    }
    _reader = Reader::Done;
    _stopReason = StopReason::NobodyReads;
    return InterruptAnswer::StopAfterCleanup;
}

InterruptAnswer Interrupts::answerCtrlC(InterruptPhase phase) noexcept
{
    if (_host->takeInterrupt() == CtrlC::NotPressed)
        return InterruptAnswer::GoOn;

    switch (phase)
    {
        case InterruptPhase::Running: _stopReason = StopReason::CtrlC; return InterruptAnswer::Cancel;
        case InterruptPhase::UnwindingStart: return InterruptAnswer::GoOn;
        case InterruptPhase::Cleanup: break;
    }

    if (_state != State::NotWarned)
    {
        _state = State::Abandoned;
        return InterruptAnswer::Abandon;
    }
    _state = State::Warned;
    _stopReason = StopReason::CtrlC;
    std::ignore = _host->write(Stream::Error, Warning);
    return InterruptAnswer::StopAfterCleanup;
}

} // namespace endo::runtime
