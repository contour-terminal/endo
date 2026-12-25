// SPDX-License-Identifier: Apache-2.0
#include <tuple>

#include <runtime/Interrupts.hpp>

namespace endo::runtime
{

void Interrupts::startProgram(std::optional<std::chrono::milliseconds> limit, Presses presses) noexcept
{
    if (presses == Presses::Forgotten)
        _state = State::NotWarned;
    _reader = Reader::Present;
    _reason = Reason::None;
    _deadline = limit.transform([this](auto duration) { return _clock->now() + duration; });
    _isDeadlineOfCleanup = false;
}

InterruptAnswer Interrupts::answer(InterruptPhase phase) noexcept
{
    auto const answer = answerForCommand(phase);
    return answer != InterruptAnswer::GoOn ? answer : answerReader(phase);
}

InterruptAnswer Interrupts::answerReader(InterruptPhase phase) noexcept
{
    if (_reader != Reader::Gone)
        return InterruptAnswer::GoOn;

    switch (phase)
    {
        case InterruptPhase::Running:
            // Stays so until the program is really ending: what asked may have finished anyway. An earlier
            // press did not end the program, as it is still running, so it was meant for a command.
            _reason = Reason::NobodyReads;
            return InterruptAnswer::Cancel;
        case InterruptPhase::UnwindingStart: _reader = Reader::Done; return InterruptAnswer::GoOn;
        case InterruptPhase::Cleanup: break;
    }
    _reader = Reader::Done;
    note(Reason::NobodyReads);
    return InterruptAnswer::StopAfterCleanup;
}

InterruptAnswer Interrupts::answerForCommand(InterruptPhase phase) noexcept
{
    auto const interrupt = _host->takeInterrupt();
    // It is asked again after a cleanup.
    if (interrupt == CtrlC::NotNeeded && phase == InterruptPhase::Running)
        return InterruptAnswer::Cancel;
    auto const answer = interrupt == CtrlC::Pressed ? answerPress(phase) : InterruptAnswer::GoOn;
    return answer == InterruptAnswer::GoOn && _deadline ? answerTime(phase) : answer;
}

InterruptAnswer Interrupts::answerPress(InterruptPhase phase) noexcept
{
    switch (phase)
    {
        case InterruptPhase::Running: note(Reason::Press); return InterruptAnswer::Cancel;
        case InterruptPhase::UnwindingStart: return InterruptAnswer::GoOn;
        case InterruptPhase::Cleanup: break;
    }

    note(Reason::Press);
    if (_state != State::NotWarned)
    {
        _state = State::Abandoned;
        return InterruptAnswer::Abandon;
    }
    _state = State::Warned;
    // A program with a limit has no terminal that could show it, and ends soon in any case.
    if (!_deadline)
        std::ignore = _host->write(Stream::Error, Warning);
    return InterruptAnswer::StopAfterCleanup;
}

InterruptAnswer Interrupts::answerTime(InterruptPhase phase) noexcept
{
    auto const now = _clock->now();
    auto const startCleanup = [&] {
        _deadline = now + CleanupLimit;
        _isDeadlineOfCleanup = true;
    };
    switch (phase)
    {
        case InterruptPhase::UnwindingStart:
            // Otherwise the program ends for a reason of its own, and still has all of its time.
            if (_reason != Reason::None)
                startCleanup();
            return InterruptAnswer::GoOn;
        case InterruptPhase::Running:
            if (now < *_deadline)
                return InterruptAnswer::GoOn;
            note(Reason::Limit);
            return InterruptAnswer::Cancel;
        case InterruptPhase::Cleanup: break;
    }

    if (now < *_deadline)
        return InterruptAnswer::GoOn;
    if (_isDeadlineOfCleanup)
    {
        _state = State::Abandoned;
        return InterruptAnswer::Abandon;
    }
    note(Reason::Limit);
    startCleanup();
    return InterruptAnswer::StopAfterCleanup;
}

void Interrupts::note(Reason reason) noexcept
{
    if (_reason == Reason::None)
        _reason = reason;
}

} // namespace endo::runtime
