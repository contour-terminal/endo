// SPDX-License-Identifier: Apache-2.0
#include <core/Clock.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>
#include <string_view>
#include <utility>

#include <platform/Streams.hpp>
#include <runtime/Host.hpp>
#include <runtime/Interrupts.hpp>
#include <runtime/RuntimeModule.hpp>

using namespace endo::runtime;
using endo::platform::WriteResult;

namespace
{

/// A host whose user presses Ctrl-C when the test says so.
class PressingHost final: public Host
{
  public:
    /// Presses Ctrl-C.
    void press() { _pressed = CtrlC::Pressed; }

    /// Another thread fails: from now on, what runs is not needed.
    void fail() { _otherwise = CtrlC::NotNeeded; }

    /// @return What was written to standard error so far.
    [[nodiscard]] std::string const& errors() const { return _errors; }

    WriteResult write(Stream stream, std::string_view text) noexcept override
    {
        if (stream == Stream::Error)
            _errors += text;
        return WriteResult::Complete;
    }

    WriteResult flush() noexcept override { return WriteResult::Complete; }

    [[nodiscard]] CtrlC takeInterrupt() noexcept override
    {
        auto const pressed = std::exchange(_pressed, CtrlC::NotPressed);
        return pressed == CtrlC::NotPressed ? _otherwise : pressed;
    }

  private:
    CtrlC _pressed = CtrlC::NotPressed;
    CtrlC _otherwise = CtrlC::NotPressed;
    std::string _errors;
};

/// Rules and their host.
struct Fixture
{
    PressingHost host;
    core::ManualClock clock { core::SteadyTimePoint {} };
    Interrupts interrupts { host, clock };

    /// What a program that asks in @p phase is told after a press.
    InterruptAnswer pressIn(InterruptPhase phase)
    {
        host.press();
        return interrupts.answer(phase);
    }
};

using enum InterruptAnswer;
using enum InterruptPhase;

} // namespace

TEST_CASE("Interrupts.nothing_pressed")
{
    auto fixture = Fixture {};
    for (auto const phase: { Running, UnwindingStart, Cleanup })
        CHECK(fixture.interrupts.answer(phase) == GoOn);
    CHECK(fixture.host.errors().empty());
}

TEST_CASE("Interrupts.a_press_ends_a_running_program")
{
    auto fixture = Fixture {};
    CHECK(fixture.pressIn(Running) == Cancel);
    CHECK(fixture.host.errors().empty());
}

TEST_CASE("Interrupts.a_press_before_the_cleanup_is_forgotten")
{
    auto fixture = Fixture {};
    CHECK(fixture.pressIn(Running) == Cancel);
    CHECK(fixture.pressIn(UnwindingStart) == GoOn);
    CHECK(fixture.host.errors().empty());
    CHECK(fixture.interrupts.answer(Cleanup) == GoOn);
    // So the next one is the first during cleanup.
    CHECK(fixture.pressIn(Cleanup) == StopAfterCleanup);
}

TEST_CASE("Interrupts.presses_during_cleanup")
{
    auto fixture = Fixture {};
    CHECK(fixture.pressIn(Cleanup) == StopAfterCleanup);
    CHECK(fixture.host.errors() == Interrupts::Warning);
    CHECK(fixture.interrupts.answer(Cleanup) == GoOn);
    CHECK(!fixture.interrupts.isCleanupAbandoned());

    CHECK(fixture.pressIn(Cleanup) == Abandon);
    CHECK(fixture.host.errors() == Interrupts::Warning);
    CHECK(fixture.interrupts.isCleanupAbandoned());
}

TEST_CASE("Interrupts.nobody_reads")
{
    auto fixture = Fixture {};
    auto& interrupts = fixture.interrupts;
    interrupts.noteWritten(WriteResult::Failed);
    CHECK(interrupts.answer(Running) == GoOn);

    // A press that a command has dealt with.
    CHECK(fixture.pressIn(Running) == Cancel);

    // Until the program ends, and then no more.
    interrupts.noteWritten(WriteResult::Closed);
    CHECK(interrupts.answerForCommand(Running) == GoOn);
    CHECK(interrupts.answer(Running) == Cancel);
    CHECK(interrupts.answer(Running) == Cancel);
    CHECK(interrupts.reason() == Interrupts::Reason::NobodyReads);
    CHECK(interrupts.answer(UnwindingStart) == GoOn);
    interrupts.noteWritten(WriteResult::Closed);
    CHECK(interrupts.answer(Cleanup) == GoOn);

    interrupts.startProgram();
    CHECK(interrupts.answer(Running) == GoOn);
    interrupts.noteWritten(WriteResult::Closed);
    CHECK(interrupts.answer(Cleanup) == StopAfterCleanup);
    CHECK(interrupts.answer(Cleanup) == GoOn);
    CHECK(fixture.host.errors().empty());

    // This is the first press during cleanup, and what ended the program stays.
    CHECK(fixture.pressIn(Cleanup) == StopAfterCleanup);
    CHECK(interrupts.reason() == Interrupts::Reason::NobodyReads);
}

TEST_CASE("Interrupts.a_failure_elsewhere_does_not_disturb_a_cleanup")
{
    auto all = Fixture {};
    all.host.fail();
    for ([[maybe_unused]] auto const time: { 1, 2, 3 })
    {
        CHECK(all.interrupts.answer(InterruptPhase::Cleanup) == InterruptAnswer::GoOn);
        CHECK(all.interrupts.answer(InterruptPhase::Running) == InterruptAnswer::Cancel);
    }
    CHECK(all.host.errors().empty());
    CHECK_FALSE(all.interrupts.isCleanupAbandoned());
    // The user can still press it.
    CHECK(all.pressIn(InterruptPhase::Cleanup) == InterruptAnswer::StopAfterCleanup);
}

TEST_CASE("Interrupts.every_program_is_warned_anew")
{
    auto fixture = Fixture {};
    CHECK(fixture.pressIn(Cleanup) == StopAfterCleanup);
    CHECK(fixture.pressIn(Cleanup) == Abandon);

    fixture.interrupts.startProgram();
    CHECK(!fixture.interrupts.isCleanupAbandoned());
    CHECK(fixture.pressIn(Cleanup) == StopAfterCleanup);
}

TEST_CASE("Interrupts.a_time_limit")
{
    constexpr auto Limit = std::chrono::milliseconds { 100 };
    auto fixture = Fixture {};
    auto& interrupts = fixture.interrupts;
    interrupts.startProgram(Limit);
    CHECK(interrupts.answer(Running) == GoOn);
    fixture.clock.advance(Limit);
    CHECK(interrupts.answer(Running) == Cancel);
    CHECK(interrupts.reason() == Interrupts::Reason::Limit);
    // The time of the cleanup starts with it, however long it took to get there.
    fixture.clock.advance(Interrupts::CleanupLimit);
    CHECK(interrupts.answer(UnwindingStart) == GoOn);
    CHECK(interrupts.answer(Cleanup) == GoOn);
    fixture.clock.advance(Interrupts::CleanupLimit);
    CHECK(interrupts.answer(Cleanup) == Abandon);

    // A cleanup that runs when the limit is reached goes on for a while.
    interrupts.startProgram(Limit);
    fixture.clock.advance(Limit);
    CHECK(interrupts.answer(Cleanup) == StopAfterCleanup);
    CHECK(interrupts.answer(Cleanup) == GoOn);
    fixture.clock.advance(Interrupts::CleanupLimit);
    CHECK(interrupts.answer(Cleanup) == Abandon);
    CHECK(fixture.host.errors().empty());

    // The first reason counts.
    interrupts.startProgram(Limit);
    CHECK(fixture.pressIn(Running) == Cancel);
    fixture.clock.advance(Limit);
    CHECK(interrupts.answer(Running) == Cancel);
    CHECK(interrupts.reason() == Interrupts::Reason::Press);

    interrupts.startProgram();
    fixture.clock.advance(Limit);
    CHECK(interrupts.answer(Running) == GoOn);
}
