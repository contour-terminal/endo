// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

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
        return std::exchange(_pressed, CtrlC::NotPressed);
    }

  private:
    CtrlC _pressed = CtrlC::NotPressed;
    std::string _errors;
};

/// Rules and their host.
struct Fixture
{
    PressingHost host;
    Interrupts interrupts { host };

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

    // Until the program ends, and then no more.
    interrupts.noteWritten(WriteResult::Closed);
    CHECK(interrupts.answerCtrlC(Running) == GoOn);
    CHECK(interrupts.answer(Running) == Cancel);
    CHECK(interrupts.answer(Running) == Cancel);
    CHECK(interrupts.stopReason() == StopReason::NobodyReads);
    CHECK(interrupts.answer(UnwindingStart) == GoOn);
    interrupts.noteWritten(WriteResult::Closed);
    CHECK(interrupts.answer(Cleanup) == GoOn);

    interrupts.startProgram();
    CHECK(interrupts.answer(Running) == GoOn);
    interrupts.noteWritten(WriteResult::Closed);
    CHECK(interrupts.answer(Cleanup) == StopAfterCleanup);
    CHECK(interrupts.answer(Cleanup) == GoOn);
    CHECK(fixture.host.errors().empty());

    // Ctrl-C counts more, and this is the first press.
    CHECK(fixture.pressIn(Cleanup) == StopAfterCleanup);
    CHECK(interrupts.stopReason() == StopReason::CtrlC);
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
