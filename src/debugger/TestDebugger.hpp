// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file TestDebugger.hpp
/// Programs under the debugger, for tests.

#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/WorkingDirectory.hpp>
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <debugger/DebuggedProgram.hpp>

namespace endo::debugger::testing
{

/// How long a test waits for something that has to come.
inline constexpr auto Patience = std::chrono::seconds { 60 };

/// Whether whoever prints has to wait.
enum class Hold : uint8_t
{
    No,
    Yes,
};

/// Keeps the events, and lets a test wait for them.
class Listener final: public IDebugEvents
{
  public:
    void onStopped(Stop const& stop) noexcept override
    {
        auto const lock = std::scoped_lock { _mutex };
        _next = stop;
        _changed.notify_all();
    }

    void onOutput(OutputKind kind, std::string_view text) noexcept override
    {
        auto lock = std::unique_lock { _mutex };
        switch (kind)
        {
            case OutputKind::Output: _output += text; break;
            case OutputKind::Errors: _errors += text; break;
            case OutputKind::Debugger: _said += text; break;
        }
        _changed.notify_all();
        _changed.wait(lock, [&] { return _hold == Hold::No; });
    }

    void onEnded(ProgramEnd const& end) noexcept override
    {
        auto const lock = std::scoped_lock { _mutex };
        _end = end;
        ++_ends;
        _changed.notify_all();
    }

    /// Holds the program where it prints, or lets it go on.
    void holdOutput(Hold hold)
    {
        auto const lock = std::scoped_lock { _mutex };
        _hold = hold;
        _changed.notify_all();
    }

    /// Waits for the next stop, or the end.
    /// @return The stop; nothing if the program ended.
    std::optional<Stop> nextStop()
    {
        auto lock = std::unique_lock { _mutex };
        REQUIRE(_changed.wait_for(lock, Patience, [&] { return _next || _end; }));
        return std::exchange(_next, std::nullopt);
    }

    /// Waits for a text in the output.
    void waitForOutput(std::string_view text)
    {
        auto lock = std::unique_lock { _mutex };
        REQUIRE(_changed.wait_for(lock, Patience, [&] { return _output.contains(text); }));
    }

    std::string output()
    {
        auto const lock = std::scoped_lock { _mutex };
        return _output;
    }

    /// What the debugger said itself.
    std::string said()
    {
        auto const lock = std::scoped_lock { _mutex };
        return _said;
    }

    std::string errors()
    {
        auto const lock = std::scoped_lock { _mutex };
        return _errors;
    }

    std::optional<ProgramEnd> end()
    {
        auto const lock = std::scoped_lock { _mutex };
        return _end;
    }

    int ends()
    {
        auto const lock = std::scoped_lock { _mutex };
        return _ends;
    }

  private:
    std::mutex _mutex;
    std::condition_variable _changed;
    std::optional<Stop> _next;
    std::string _output;
    std::string _errors;
    std::string _said;
    std::optional<ProgramEnd> _end;
    int _ends = 0;
    Hold _hold = Hold::No;
};

// Windows needs a drive for an absolute path.
#if defined(_WIN32)
inline constexpr auto File = std::string_view { "C:/work/program.endo" };
inline constexpr auto OtherFile = std::string_view { "C:/work/other.endo" };
#else
inline constexpr auto File = std::string_view { "/work/program.endo" };
inline constexpr auto OtherFile = std::string_view { "/work/other.endo" };
#endif

/// @return Where the programs of the tests keep their values: as usual, unless the environment says
/// collected.
[[nodiscard]] inline codegen::ValueMemory memoryOfTests()
{
    auto const variables = core::platform::nativeProcessEnvironment();
    return variables->get("ENDO_TEST_MEMORY") == "collected" ? codegen::ValueMemory::Collected
                                                             : LaunchOptions {}.memory;
}

/// What programs run on, and who hears of them.
struct World
{
    /// @param source The program.
    /// @param file What its file is called.
    explicit World(std::string source, std::filesystem::path const& file = File)
    {
        files.addFile(file, std::move(source));
    }

    /// Launches a program.
    std::expected<std::unique_ptr<IDebugSession>, std::vector<std::string>> launch(
        std::filesystem::path const& file = File, StopAtStart stop = StopAtStart::No)
    {
        auto launcher = DebugLauncher { { .variables = *variables,
                                          .directory = *directory,
                                          .files = files,
                                          .endoProgram = "endo",
                                          .stepsOfExpressions = stepsOfExpressions } };
        return launcher.launch(
            { .program = file, .arguments = {}, .moduleFolders = {}, .stopAtStart = stop, .memory = memory },
            events);
    }

    core::platform::testing::InMemoryFileSystem files;
    std::unique_ptr<core::platform::ProcessEnvironment> variables =
        core::platform::nativeProcessEnvironment();
    std::unique_ptr<core::platform::WorkingDirectory> directory = core::platform::nativeWorkingDirectory();
    Listener events;
    codegen::ValueMemory memory = memoryOfTests();
    uint64_t stepsOfExpressions = 300'000; ///< Few, as the engine is slow with its checks on.
};

/// Breakpoints at some lines, and nothing else.
inline std::vector<WantedBreakpoint> at(std::vector<uint32_t> const& lines)
{
    return lines | std::views::transform([](uint32_t line) {
               return WantedBreakpoint { .line = line, .condition = {}, .hits = {}, .logMessage = {} };
           })
           | std::ranges::to<std::vector>();
}

/// A program under the debugger, and who uses it.
class Debugged
{
  public:
    /// @param source The program.
    /// @param stop Whether it stops at its start.
    /// @param stepsOfExpressions DebugSurroundings::stepsOfExpressions; nothing for few.
    explicit Debugged(std::string source,
                      StopAtStart stop = StopAtStart::No,
                      std::optional<uint64_t> stepsOfExpressions = std::nullopt):
        Debugged { File, std::move(source), stop, stepsOfExpressions }
    {
    }

    /// @param file A file of this computer to run.
    explicit Debugged(std::filesystem::path const& file, StopAtStart stop):
        Debugged { file, *core::platform::NativeFileSystem::instance().readFile(file), stop, {} }
    {
    }

    IDebugSession& session() { return *_session; }

    Listener& events() { return _world.events; }

    /// Sets breakpoints.
    /// @return The lines that they are at; 0 for one that has none.
    std::vector<uint32_t> breakAt(std::vector<uint32_t> const& lines)
    {
        auto result = std::vector<uint32_t> {};
        for (auto const& each: _session->setBreakpoints(_file, at(lines)))
            result.push_back(each.line.value_or(0));
        return result;
    }

    /// The line on which the innermost function stands.
    uint32_t line()
    {
        auto const page = _session->stack(0, 1);
        REQUIRE(page.has_value());
        REQUIRE(page->frames.size() == 1);
        return page->frames.front().place.value_or(SourcePlace {}).line;
    }

    /// Goes on to the next stop.
    /// @return Its line; nothing if the program ended.
    std::optional<uint32_t> go(ResumeKind kind)
    {
        REQUIRE(_session->resume(kind).has_value());
        return _world.events.nextStop().transform([&](Stop const&) { return line(); });
    }

    /// Steps to the end.
    /// @return All lines at which it stopped.
    std::vector<uint32_t> walk(ResumeKind kind)
    {
        REQUIRE(_session->start().has_value());
        auto lines = std::vector<uint32_t> {};
        if (!_world.events.nextStop())
            return lines;
        lines.push_back(line());
        while (auto const next = go(kind))
            lines.push_back(*next);
        return lines;
    }

  private:
    Debugged(std::filesystem::path file,
             std::string source,
             StopAtStart stop,
             std::optional<uint64_t> stepsOfExpressions):
        _file { std::move(file) }, _world { std::move(source), _file }
    {
        _world.stepsOfExpressions = stepsOfExpressions.value_or(_world.stepsOfExpressions);
        auto launched = _world.launch(_file, stop);
        if (!launched)
            FAIL(launched.error().front());
        _session = *std::move(launched);
    }

    std::filesystem::path _file;
    World _world;
    std::unique_ptr<IDebugSession> _session;
};

using Lines = std::vector<uint32_t>;

} // namespace endo::debugger::testing
