// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <debugger/DebugSession.hpp>

/// @file FakeProgram.hpp
/// A program for tests of whoever talks to a debugger. It has lines and nothing else, and runs on its own
/// thread as a real one.

namespace endo::dap::testing
{

/// A line of a program.
struct FakeLine
{
    std::string output;                                       ///< What it prints; may be empty.
    debugger::OutputKind kind = debugger::OutputKind::Output; ///< Where to.
    bool hasCode = true;                                      ///< Whether it can stop there.
    bool isEndless = false;                                   ///< Whether it waits until somebody ends it.
};

/// A program and what became of it.
struct FakeProgram
{
    std::vector<FakeLine> lines;
    debugger::ProgramEnd end;                            ///< How it ends by itself.
    std::vector<std::string> mistakes;                   ///< Why it cannot be launched, if there are any.
    std::optional<debugger::LaunchOptions> options;      ///< What it was launched with.
    std::vector<debugger::WantedBreakpoint> breakpoints; ///< What was asked for last.
    std::string problem;                                 ///< Of each stop at a breakpoint.
    int terminations = 0;                                ///< How often it was asked to end.
    bool isGone = false;                                 ///< Whether its session was destroyed.
};

/// Runs a FakeProgram. The top level is its only function, which a function of endo calls.
class FakeSession final: public debugger::IDebugSession
{
  public:
    FakeSession(FakeProgram& program, debugger::IDebugEvents& events):
        _program { &program }, _events { &events }
    {
    }

    ~FakeSession() override
    {
        {
            auto const lock = std::scoped_lock { _mutex };
            _mustEnd = true;
        }
        _changed.notify_all();
        if (_thread.joinable())
            _thread.join();
        _program->isGone = true;
    }

    FakeSession(FakeSession const&) = delete;
    FakeSession(FakeSession&&) = delete;
    FakeSession& operator=(FakeSession const&) = delete;
    FakeSession& operator=(FakeSession&&) = delete;

    [[nodiscard]] std::vector<debugger::Breakpoint> setBreakpoints(
        std::filesystem::path const& file, std::span<debugger::WantedBreakpoint const> wanted) override
    {
        auto const lock = std::scoped_lock { _mutex };
        auto result = std::vector<debugger::Breakpoint> {};
        auto const isOwn = file == _program->options->program;
        if (isOwn)
            _breakpoints.clear();
        _program->breakpoints.assign(wanted.begin(), wanted.end());
        for (auto const& each: wanted)
        {
            auto const line = each.line;
            auto real = line;
            while (real <= _program->lines.size() && !_program->lines[real - 1].hasCode)
                ++real;
            auto const id = line + 100;
            if (!isOwn || real > _program->lines.size())
            {
                result.push_back({ .id = id, .line = {}, .message = "there is no code" });
                continue;
            }
            _breakpoints.emplace(real, id);
            result.push_back({ .id = id, .line = real, .message = {} });
        }
        return result;
    }

    [[nodiscard]] std::expected<void, debugger::Refusal> start() override
    {
        if (_thread.joinable())
            return std::unexpected { debugger::Refusal::AlreadyStarted };
        _thread = std::thread { [this] { run(); } };
        return {};
    }

    [[nodiscard]] std::expected<void, debugger::Refusal> resume(debugger::ResumeKind kind) override
    {
        {
            auto const lock = std::scoped_lock { _mutex };
            if (!_isStopped)
                return std::unexpected { debugger::Refusal::NotStopped };
            _isStopped = false;
            _isStepping = kind == debugger::ResumeKind::StepOver || kind == debugger::ResumeKind::StepIn;
            ++_generation;
        }
        _changed.notify_all();
        return {};
    }

    void pause() override
    {
        {
            auto const lock = std::scoped_lock { _mutex };
            _mustPause = true;
        }
        _changed.notify_all();
    }

    void terminate() override
    {
        {
            auto const lock = std::scoped_lock { _mutex };
            ++_program->terminations;
            _mustEnd = true;
        }
        _changed.notify_all();
    }

    [[nodiscard]] std::expected<debugger::StackPage, debugger::Refusal> stack(uint32_t first,
                                                                              uint32_t count) override
    {
        auto const lock = std::scoped_lock { _mutex };
        if (!_isStopped)
            return std::unexpected { debugger::Refusal::NotStopped };
        auto const all = std::vector<debugger::StackFrame> {
            { .function = "top level",
              .place =
                  debugger::SourcePlace { .file = _program->options->program, .line = _line, .column = 5 } },
            { .function = "endo", .place = {} },
        };
        return debugger::StackPage { .frames = all | std::views::drop(first) | std::views::take(count)
                                               | std::ranges::to<std::vector>(),
                                     .total = static_cast<uint32_t>(all.size()) };
    }

    [[nodiscard]] std::expected<std::vector<debugger::Scope>, debugger::Refusal> scopes(
        uint32_t frame) override
    {
        auto const lock = std::scoped_lock { _mutex };
        if (!_isStopped)
            return std::unexpected { debugger::Refusal::NotStopped };
        if (frame > 1)
            return std::unexpected { debugger::Refusal::NoSuchFrame };
        if (frame == 1)
            return {};
        return std::vector<debugger::Scope> {
            { .kind = debugger::ScopeKind::Locals, .variables = group(1) },
            { .kind = debugger::ScopeKind::TopLevel, .variables = group(2) },
        };
    }

    [[nodiscard]] std::expected<std::vector<debugger::Variable>, debugger::Refusal> variables(
        debugger::VariablesId id, uint32_t first, uint32_t count) override
    {
        auto const lock = std::scoped_lock { _mutex };
        if (!_isStopped)
            return std::unexpected { debugger::Refusal::NotStopped };
        auto all = std::vector<debugger::Variable> {};
        if (id == group(1))
            all = { { .name = "line", .type = "i64", .text = std::to_string(_line), .parts = {} },
                    { .name = "names", .type = "list<str>", .text = "[a; b]", .parts = group(3) } };
        else if (id == group(3))
            all = { { .name = "[0]", .type = "str", .text = "a", .parts = {} },
                    { .name = "[1]", .type = "str", .text = "b", .parts = {} } };
        else if (id != group(2))
            return std::unexpected { debugger::Refusal::NoSuchVariables };
        return all | std::views::drop(first) | std::views::take(count) | std::ranges::to<std::vector>();
    }

    [[nodiscard]] std::expected<debugger::Variable, std::string> evaluate(
        uint32_t frame, std::string_view expression) override
    {
        auto const lock = std::scoped_lock { _mutex };
        if (!_isStopped || frame > 0)
            return std::unexpected { std::format("no value in frame {}", frame) };
        return debugger::Variable { .name = std::string { expression },
                                    .type = "i64",
                                    .text = std::format("<{}>", expression),
                                    .parts = group(3) };
    }

  private:
    /// Names a group of variables until the program goes on.
    [[nodiscard]] debugger::VariablesId group(uint32_t number) const
    {
        return debugger::VariablesId { (_generation * 10) + number };
    }

    void run()
    {
        if (_program->options->stopAtStart == debugger::StopAtStart::Yes && !_program->lines.empty())
            stop({ .reason = debugger::StopReason::Start, .breakpoint = {}, .problem = {} }, 1);
        for (auto const& [index, line]: std::views::enumerate(_program->lines))
        {
            if (!line.hasCode)
                continue;
            if (auto const reason = reasonAt(static_cast<uint32_t>(index) + 1))
                stop(*reason, static_cast<uint32_t>(index) + 1);
            if (isAskedToEnd())
            {
                _events->onEnded({ .exitCode = 130, .message = {} });
                return;
            }
            if (!line.output.empty())
                _events->onOutput(line.kind, line.output);
            if (line.isEndless)
                waitForever(static_cast<uint32_t>(index) + 1);
        }
        _events->onEnded(isAskedToEnd() ? debugger::ProgramEnd { .exitCode = 130, .message = {} }
                                        : _program->end);
    }

    [[nodiscard]] bool isAskedToEnd()
    {
        auto const lock = std::scoped_lock { _mutex };
        return _mustEnd;
    }

    [[nodiscard]] std::optional<debugger::Stop> reasonAt(uint32_t line)
    {
        auto const lock = std::scoped_lock { _mutex };
        // It has stopped here at the start already.
        if (_line == line)
            return std::nullopt;
        if (auto const found = _breakpoints.find(line); found != _breakpoints.end())
            return debugger::Stop { .reason = debugger::StopReason::Breakpoint,
                                    .breakpoint = found->second,
                                    .problem = _program->problem };
        if (std::exchange(_isStepping, false))
            return debugger::Stop { .reason = debugger::StopReason::Step, .breakpoint = {}, .problem = {} };
        return std::nullopt;
    }

    /// Tells of a stop and waits until the program goes on.
    void stop(debugger::Stop const& stop, uint32_t line)
    {
        {
            auto const lock = std::scoped_lock { _mutex };
            if (_mustEnd)
                return;
            _isStopped = true;
            _line = line;
        }
        _events->onStopped(stop);
        auto lock = std::unique_lock { _mutex };
        _changed.wait(lock, [&] { return !_isStopped || _mustEnd; });
        _isStopped = false;
    }

    void waitForever(uint32_t line)
    {
        while (true)
        {
            {
                auto lock = std::unique_lock { _mutex };
                _changed.wait(lock, [&] { return _mustPause || _mustEnd; });
                if (_mustEnd)
                    return;
                _mustPause = false;
            }
            stop({ .reason = debugger::StopReason::Pause, .breakpoint = {}, .problem = {} }, line);
        }
    }

    FakeProgram* _program;           ///< Never null.
    debugger::IDebugEvents* _events; ///< Never null.
    std::mutex _mutex;               ///< Guards the others but the thread.
    std::condition_variable _changed;
    std::map<uint32_t, uint32_t> _breakpoints; ///< Their numbers, by line.
    uint32_t _line = 0;                        ///< Where it has stopped last.
    uint32_t _generation = 0;                  ///< Counts how often it went on.
    bool _isStopped = false;
    bool _isStepping = false;
    bool _mustPause = false;
    bool _mustEnd = false;
    std::thread _thread;
};

/// Launches one FakeProgram.
class FakeLauncher final: public debugger::IDebugLauncher
{
  public:
    explicit FakeLauncher(FakeProgram& program): _program { &program } {}

    [[nodiscard]] std::expected<std::unique_ptr<debugger::IDebugSession>, std::vector<std::string>> launch(
        debugger::LaunchOptions const& options, debugger::IDebugEvents& events) override
    {
        _program->options = options;
        if (!_program->mistakes.empty())
            return std::unexpected { _program->mistakes };
        return std::make_unique<FakeSession>(*_program, events);
    }

  private:
    FakeProgram* _program; ///< Never null.
};

} // namespace endo::dap::testing
