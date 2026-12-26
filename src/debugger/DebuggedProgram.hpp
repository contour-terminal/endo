// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file DebuggedProgram.hpp
/// Runs a program under Isoline's debugger.
///
/// The program runs on a thread of its own. Where it stops, that thread waits in onStop(), and does there
/// what the user asks for in the meantime, since only it may read and call the paused program.
///
/// Steps by a line are made here, and not with isoline::symbols::StepDriver. That one needs a newer Isoline
/// than endo is pinned to, and a symbols::ISymbolSource, whose variables cannot be objects of the garbage
/// collector, as nearly all values of Endo are. What it is mostly for, inlined functions and the code that
/// sets up a function, Endo does not have. To be looked at again when the pin moves.

#include <core/platform/FileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/WorkingDirectory.hpp>

#include <condition_variable>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

#include <debugger/DebugSession.hpp>
#include <debugger/DebuggedModules.hpp>
#include <debugger/Expressions.hpp>
#include <debugger/ProgramOutput.hpp>
#include <debugger/Values.hpp>
#include <isoline/debug/Debugger.hpp>
#include <platform/Process.hpp>
#include <program/Program.hpp>
#include <program/System.hpp>
#include <runtime/DebugAccess.hpp>

namespace endo::debugger
{

/// What debugged programs run on. Everything it refers to must outlive them.
struct DebugSurroundings
{
    core::platform::ProcessEnvironment& variables;                    ///< The environment variables.
    core::platform::WorkingDirectory& directory;                      ///< The working directory.
    core::platform::FileSystem const& files;                          ///< Where the source is.
    std::filesystem::path endoProgram;                                ///< Runs `.endo` and WebAssembly files.
    platform::ProcessManager& processes = program::nativeProcesses(); ///< Starts programs.
    /// How many steps of the engine the code of an expression may take. There is a limit of time, too.
    uint64_t stepsOfExpressions = 20'000'000;
};

/// Compiles programs and runs them under Isoline's debugger.
class DebugLauncher final: public IDebugLauncher
{
  public:
    /// @param surroundings What the programs run on.
    explicit DebugLauncher(DebugSurroundings surroundings): _surroundings { std::move(surroundings) } {}

    [[nodiscard]] std::expected<std::unique_ptr<IDebugSession>, std::vector<std::string>> launch(
        LaunchOptions const& options, IDebugEvents& events) override;

  private:
    DebugSurroundings _surroundings;
};

/// A program that runs, or is to run, under Isoline's debugger.
class DebuggedProgram final: public IDebugSession, private isoline::debug::IDebugHandler
{
  public:
    /// @param surroundings What it runs on.
    /// @param options How it was launched.
    /// @param program The program. All of its modules are in Program::library.
    /// @param modules Those of them that have source.
    /// @param expressions Compiles what the user asks for.
    /// @param output Where its output and all events go.
    DebuggedProgram(DebugSurroundings surroundings,
                    LaunchOptions options,
                    program::Program program,
                    DebuggedModules modules,
                    std::unique_ptr<ExpressionCompiler> expressions,
                    std::unique_ptr<ProgramOutput> output);

    DebuggedProgram(DebuggedProgram const&) = delete;
    DebuggedProgram(DebuggedProgram&&) = delete;
    DebuggedProgram& operator=(DebuggedProgram const&) = delete;
    DebuggedProgram& operator=(DebuggedProgram&&) = delete;
    ~DebuggedProgram() override;

    [[nodiscard]] std::vector<Breakpoint> setBreakpoints(std::filesystem::path const& file,
                                                         std::span<WantedBreakpoint const> wanted) override;
    [[nodiscard]] std::expected<void, Refusal> start() override;
    [[nodiscard]] std::expected<void, Refusal> resume(ResumeKind kind) override;
    void pause() override;
    void terminate() override;
    [[nodiscard]] std::expected<StackPage, Refusal> stack(uint32_t first, uint32_t count) override;
    [[nodiscard]] std::expected<std::vector<Scope>, Refusal> scopes(uint32_t frame) override;
    [[nodiscard]] std::expected<Variable, std::string> evaluate(uint32_t frame,
                                                                std::string_view expression) override;
    [[nodiscard]] std::expected<std::vector<Variable>, Refusal> variables(VariablesId group,
                                                                          uint32_t first,
                                                                          uint32_t count) override;

  private:
    /// How far the program is.
    enum class Phase : uint8_t
    {
        Ready,   ///< Not started.
        Running, ///< It runs, or is about to.
        Stopped, ///< It waits for the user.
        Ended,   ///< It is over.
    };

    /// What the program goes on for, until it can be shown.
    struct Goal
    {
        ResumeKind kind = ResumeKind::Continue; ///< How it goes on; nothing to reach with Continue.
        StopReason reason = StopReason::Step;   ///< What to say once it is reached.
    };

    /// What to look at where the program has reached a breakpoint of the user.
    struct Check
    {
        uint32_t id = 0;         ///< Breakpoint::id.
        WantedBreakpoint wanted; ///< What the user has said.
        /// The condition, by the function that the line is in; none if there is none.
        std::map<uint32_t, ExpressionCompiler::Result> conditions;
        /// The same for the message. It gives a `str`.
        std::map<uint32_t, ExpressionCompiler::Result> messages;
    };

    /// A Check, and how often it was reached.
    struct CountedCheck
    {
        std::shared_ptr<Check const> check; ///< Never null.
        uint32_t hits = 0;                  ///< Only with the condition true.
    };

    /// The breakpoints of the user at a line.
    struct UserBreakpoint
    {
        std::vector<CountedCheck> checks;              ///< In the order in which they were set.
        std::vector<isoline::debug::BreakpointId> set; ///< Those of the debugger.
    };

    /// The variables of a frame.
    struct FrameVariables
    {
        uint32_t frame = 0; ///< The frame, by its place in PausedGuest::frames().
        ScopeKind kind {};  ///< Which of them.
    };

    /// What a VariablesId stands for.
    using VariablesGroup = std::variant<FrameVariables, ValueWithParts>;

    /// What to do on the program's thread while it is stopped.
    using Task = std::function<void(isoline::debug::PausedGuest&)>;

    [[nodiscard]] isoline::debug::Resume onStop(isoline::debug::PausedGuest& guest) override;

    /// Runs the program, on its thread.
    void run() noexcept;

    /// Makes the Check of a breakpoint. On the user's side.
    [[nodiscard]] Check checkFor(uint32_t id,
                                 WantedBreakpoint const& wanted,
                                 SourceModule const& source,
                                 SourceLines::Line const& line);

    /// Looks at a breakpoint that the program has reached. On the program's thread, as all that follow.
    /// @return The stop, if it is to stop for it.
    [[nodiscard]] std::optional<Stop> reach(isoline::debug::PausedGuest& guest, CountedCheck& counted);

    /// What an expression has given.
    struct Computed
    {
        RawValue value; ///< The value. If it is counted, whoever gets it owns it.
        std::vector<uint32_t>
            descriptions; ///< See TypeOfValue::descriptions, for the type of the expression.
    };

    /// Computes an expression for a frame, by its place in PausedGuest::frames().
    /// @return Its value, as long as the innermost api::RootScope; or why there is none.
    [[nodiscard]] std::expected<Computed, std::string> compute(isoline::debug::PausedGuest& guest,
                                                               uint32_t frame,
                                                               Expression& expression);

    /// Finds a variable of a frame, or a field of it.
    /// @param path The name of the variable, and those of the fields; can be empty.
    /// @return It; nothing if there is none.
    [[nodiscard]] std::optional<ShownValue> followPath(isoline::debug::PausedGuest& guest,
                                                       uint32_t frame,
                                                       std::span<std::string_view const> path) const;

    /// @return Where a frame stands in its source.
    [[nodiscard]] static codegen::SourcePlace placeOf(SourceModule const& source,
                                                      isoline::debug::FrameInfo const& frame);

    /// @return Where the top-level statements of the module of @p frame stand; nothing if they have ended.
    [[nodiscard]] std::optional<codegen::SourcePlace> placeOfMain(
        isoline::debug::PausedGuest const& guest, isoline::debug::FrameInfo const& frame) const;

    /// @return A value for the user, who can ask for its parts until the program goes on.
    [[nodiscard]] Variable asVariable(ShownValue value);

    /// Whether the goal is reached where the program is, or how it goes on.
    /// @return Nothing if it is reached.
    [[nodiscard]] std::optional<isoline::debug::Resume> towardsGoal(isoline::debug::PausedGuest& guest);

    /// Has the program ask for Ctrl-C at the next line, call or end of a function that it comes to, and from
    /// then on. The user's wish to end counts as Ctrl-C, so nothing but cleanup runs then.
    /// @return How it goes on.
    [[nodiscard]] isoline::debug::Resume towardsEnd(isoline::debug::PausedGuest& guest) const;

    /// Shows the stopped program to the user until that lets it go on.
    /// @return How it does.
    [[nodiscard]] isoline::debug::Resume show(isoline::debug::PausedGuest& guest, Stop const& stop);

    /// Has the program's thread do @p task, and waits for it.
    /// @return Nothing; or NotStopped, and nothing was done.
    [[nodiscard]] std::expected<void, Refusal> perform(Task const& task);

    /// Sets the debugger's breakpoints as _wanted says. Only while the debugger may be used.
    void applyBreakpoints();

    /// The frames that have source, the innermost first, by their place among all.
    [[nodiscard]] std::vector<uint32_t> shownFrames(isoline::debug::PausedGuest const& guest) const;

    /// Reads variables. On the program's thread, as the next two.
    /// @return All of a frame, or the parts @p first and following of a value.
    [[nodiscard]] std::vector<ShownValue> read(isoline::debug::PausedGuest& guest,
                                               VariablesGroup const& group,
                                               uint32_t first,
                                               uint32_t count) const;

    /// @return What to ask for a group with, until the program goes on.
    [[nodiscard]] VariablesId remember(VariablesGroup group);

    /// Ends every VariablesId. The program can go on only then, since the groups hold its values.
    void forgetVariables();

    /// Takes the user from a counted value that the debugger has had. Does nothing for others.
    void release(isoline::debug::PausedGuest& guest, RawValue const& value) const;

    DebugSurroundings _surroundings;
    LaunchOptions _options;
    program::Program _program;
    DebuggedModules _modules;                         ///< Changed on the program's thread only.
    std::unique_ptr<ExpressionCompiler> _expressions; ///< Used on the user's side only.
    std::unique_ptr<ProgramOutput> _output;

    std::mutex _mutex;                 ///< Guards the members up to the next blank line.
    std::condition_variable _changed;  ///< Something of them did.
    Phase _phase = Phase::Ready;       ///< How far it is.
    Task const* _task = nullptr;       ///< What its thread is to do; null if nothing.
    std::optional<ResumeKind> _answer; ///< How the user wants it to go on.
    bool _isPauseWanted = false;       ///< Whether the user asked for a stop.
    bool _isEndWanted = false;         ///< Whether the user asked for the end.
    /// By file and line: the breakpoints that there are to be.
    std::map<std::pair<std::size_t, uint32_t>, std::vector<std::shared_ptr<Check const>>> _wanted;
    bool _isWantedNew = false; ///< Whether the debugger does not know them yet.

    std::map<std::pair<std::filesystem::path, uint32_t>, uint32_t> _ids; ///< Of all breakpoints ever set.
    std::map<std::pair<std::size_t, uint32_t>, UserBreakpoint> _set;     ///< What the debugger has.
    Goal _goal;                                  ///< Used on the program's thread only, as the next three.
    std::optional<runtime::DebugAccess> _access; ///< There while the program runs.
    runtime::Session* _session = nullptr;        ///< There as long as _access.
    std::vector<VariablesGroup> _groups;         ///< What the user can ask for at this stop.
    uint32_t _firstGroup = 1;                    ///< The VariablesId of the first one; never used again.
    std::vector<RawValue> _results;              ///< The counted values of expressions, until it goes on.

    isoline::debug::Debugger _debugger; ///< Outlives the thread, whose session uses it.
    std::thread _thread;                ///< Runs the program; the destructor waits for it.
};

} // namespace endo::debugger
