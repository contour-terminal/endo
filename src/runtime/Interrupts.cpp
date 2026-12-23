// SPDX-License-Identifier: Apache-2.0
#include <runtime/Interrupts.hpp>

namespace endo::runtime
{

InterruptAnswer Interrupts::answer(InterruptPhase phase) noexcept
{
    if (_host->takeInterrupt() == CtrlC::NotPressed)
        return InterruptAnswer::GoOn;

    switch (phase)
    {
        case InterruptPhase::Running: return InterruptAnswer::Cancel;
        case InterruptPhase::UnwindingStart: return InterruptAnswer::GoOn;
        case InterruptPhase::Cleanup: break;
    }

    if (_state != State::NotWarned)
    {
        _state = State::Abandoned;
        return InterruptAnswer::Abandon;
    }
    _state = State::Warned;
    _host->write(Stream::Error, Warning);
    return InterruptAnswer::StopAfterCleanup;
}

} // namespace endo::runtime
