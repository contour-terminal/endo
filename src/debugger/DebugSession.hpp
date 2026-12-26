// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <codegen/Compiler.hpp>

/// @file DebugSession.hpp
/// A program that runs under a debugger, as the one sees it who talks to the user: an editor's protocol, or a
/// test. Nothing here knows of a protocol, of WebAssembly, or of Isoline.
///
/// The order of calls:
/// 1. IDebugLauncher::launch() checks and compiles the program. Its lines are known from then on, so a
///    protocol asks its user for breakpoints only now.
/// 2. IDebugSession::setBreakpoints(), once for each file.
/// 3. IDebugSession::start(). From here on IDebugEvents is called.
/// 4. After each IDebugEvents::onStopped(): stack(), scopes() and variables() as wanted, then resume().
/// 5. IDebugEvents::onEnded() comes exactly once, last of all events. Then the session is destroyed.
///
/// Lines and columns count from 1, and columns count Unicode characters. Every text is valid UTF-8: what a
/// program prints otherwise is replaced.

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace endo::debugger
{

/// Whether a program stops before its first line.
enum class StopAtStart : uint8_t
{
    No,
    Yes,
};

/// What to run.
struct LaunchOptions
{
    std::filesystem::path program;                    ///< The file, absolute or from the working directory.
    std::vector<std::string> arguments;               ///< What the program sees as `args`.
    std::vector<std::filesystem::path> moduleFolders; ///< Where modules are looked for besides.
    StopAtStart stopAtStart = StopAtStart::No;        ///< Whether to stop before the first line.
    /// Where it keeps its values. One that cannot count them has them collected in any case.
    codegen::ValueMemory memory = codegen::ValueMemory::Collected;
};

/// Why a program is stopped.
enum class StopReason : uint8_t
{
    Start,      ///< It has not run anything yet (LaunchOptions::stopAtStart).
    Breakpoint, ///< It came to a line with a breakpoint. This is told rather than Step if both are true.
    Step,       ///< The step asked for is done.
    Pause,      ///< IDebugSession::pause() asked for it.
};

/// A stop.
struct Stop
{
    StopReason reason {};               ///< Why.
    std::optional<uint32_t> breakpoint; ///< The Breakpoint::id, if it is for one.
    /// What was wrong with the condition of the breakpoint, so that the program stops in any case; else
    /// empty.
    std::string problem;

    /// Equal when all are.
    [[nodiscard]] bool operator==(Stop const&) const = default;
};

/// How a program goes on.
enum class ResumeKind : uint8_t
{
    Continue, ///< To the next breakpoint, or its end.
    StepOver, ///< To the next line of the same function, or back in its caller.
    StepIn,   ///< To the next line, also in a function that this one calls, if that has source.
    StepOut,  ///< Until the function has returned to its caller.
};

/// How the number of times that a breakpoint was reached is compared.
enum class HitComparison : uint8_t
{
    Equal,
    Less,
    LessOrEqual,
    Greater,
    GreaterOrEqual,
    Multiple, ///< It is a multiple of the number.
};

/// How often a breakpoint has to be reached.
struct HitRule
{
    HitComparison comparison {}; ///< How to compare.
    uint32_t number = 0;         ///< With what; not 0 for Multiple.

    /// Equal when both are.
    [[nodiscard]] bool operator==(HitRule const&) const = default;
};

/// @param rule A rule.
/// @param hits How often a breakpoint was reached, this time included.
/// @return Whether it counts this time.
[[nodiscard]] constexpr bool isMet(HitRule const& rule, uint32_t hits) noexcept
{
    switch (rule.comparison)
    {
        case HitComparison::Equal: return hits == rule.number;
        case HitComparison::Less: return hits < rule.number;
        case HitComparison::LessOrEqual: return hits <= rule.number;
        case HitComparison::Greater: return hits > rule.number;
        case HitComparison::GreaterOrEqual: return hits >= rule.number;
        case HitComparison::Multiple: return rule.number != 0 && hits % rule.number == 0;
    }
    return true;
}

/// A breakpoint that the user wants.
struct WantedBreakpoint
{
    uint32_t line = 0; ///< The line.
    /// An expression that has to be true; empty for none. If it is wrong or fails, the program stops, and
    /// Stop::problem says why.
    std::string condition;
    std::optional<HitRule> hits; ///< How often it has to be reached with the condition true.
    /// What to tell instead of stopping, with expressions in braces; empty to stop.
    std::string logMessage;

    /// Equal when all are.
    [[nodiscard]] bool operator==(WantedBreakpoint const&) const = default;
};

/// A breakpoint as it was set.
struct Breakpoint
{
    uint32_t id = 0; ///< Its number, never 0. The same file and line keep their number in a session.
    /// The line it is really at: the one asked for, or the next one with code. Nothing if there is none, or
    /// if the program does not use the file; the program never stops for it then.
    std::optional<uint32_t> line;
    std::string message; ///< Why it has no line, or what is wrong with its condition or message; or empty.

    /// Equal when all are.
    [[nodiscard]] bool operator==(Breakpoint const&) const = default;
};

/// A place in a source file.
struct SourcePlace
{
    std::filesystem::path file; ///< Absolute.
    uint32_t line = 0;          ///< The line.
    uint32_t column = 0;        ///< The column.

    /// Equal when all are.
    [[nodiscard]] bool operator==(SourcePlace const&) const = default;
};

/// A function that is being called.
struct StackFrame
{
    std::string function;             ///< Its name, for a person.
    std::optional<SourcePlace> place; ///< Where it stands; nothing for functions of endo itself.

    /// Equal when both are.
    [[nodiscard]] bool operator==(StackFrame const&) const = default;
};

/// A part of the call stack.
struct StackPage
{
    std::vector<StackFrame> frames; ///< The innermost first.
    uint32_t total = 0;             ///< How many there are in all.
};

/// Names a group of variables: those of a scope, or the parts of a value. It is good until the program goes
/// on; IDebugSession::variables() refuses it afterwards, and never takes it for another one.
enum class VariablesId : uint32_t
{
};

/// There are no variables, such as the parts of a number.
inline constexpr auto NoVariables = VariablesId { 0 };

/// What the variables of a scope are.
enum class ScopeKind : uint8_t
{
    Locals,   ///< Parameters and variables of the function, those included that a lambda captured.
    TopLevel, ///< The values of the file outside of functions.
};

/// Variables of a frame that are shown together.
struct Scope
{
    ScopeKind kind {};        ///< What they are.
    VariablesId variables {}; ///< What to ask for them with.
};

/// A variable, or a part of a value.
struct Variable
{
    std::string name;     ///< Its name; `[3]` for an element of a list.
    std::string type;     ///< Its type, as Endo writes it; empty if it is not known.
    std::string text;     ///< Its value; a long one is cut, and ends with `…`.
    VariablesId parts {}; ///< Its parts; NoVariables if it has none, or they cannot be shown.
};

/// Why a question or an order was refused.
enum class Refusal : uint8_t
{
    NotStopped,      ///< The program runs, has not been started, or has ended.
    AlreadyStarted,  ///< start() was called before.
    NoSuchFrame,     ///< The stack has no such frame.
    NoSuchVariables, ///< There is no such group of variables, or the program went on since.
};

/// @param refusal Why something was refused.
/// @return It for a person.
[[nodiscard]] constexpr std::string_view describe(Refusal refusal) noexcept
{
    switch (refusal)
    {
        case Refusal::NotStopped: return "the program is not stopped";
        case Refusal::AlreadyStarted: return "the program was started already";
        case Refusal::NoSuchFrame: return "there is no such frame";
        case Refusal::NoSuchVariables: return "the program has gone on since";
    }
    return {};
}

/// Who wrote some output.
enum class OutputKind : uint8_t
{
    Output,   ///< The program or its commands, to standard output.
    Errors,   ///< The same, to standard error.
    Debugger, ///< The debugger itself, such as the message of a breakpoint.
};

/// How a program ended.
struct ProgramEnd
{
    int exitCode = 0;    ///< The exit code that `endo FILE` would have had.
    std::string message; ///< Why it failed, with the place, without a line break; empty if there is nothing
                         ///< to say. It was not sent as output.

    /// Equal when both are.
    [[nodiscard]] bool operator==(ProgramEnd const&) const = default;
};

/// Hears what a program does.
///
/// It is called on threads of the session, never on two at once. It must not throw, call the session, or
/// wait for a thread that does: it passes on what it hears.
class IDebugEvents
{
  public:
    IDebugEvents() = default;
    IDebugEvents(IDebugEvents const&) = delete;
    IDebugEvents(IDebugEvents&&) = delete;
    IDebugEvents& operator=(IDebugEvents const&) = delete;
    IDebugEvents& operator=(IDebugEvents&&) = delete;
    virtual ~IDebugEvents() = default;

    /// The program is stopped, until IDebugSession::resume(). What it printed before has been told, but what
    /// commands in the background print can still come.
    /// @param stop Why.
    virtual void onStopped(Stop const& stop) noexcept = 0;

    /// Something was printed.
    /// @param kind Where to.
    /// @param text What, with its line breaks; not always whole lines, but whole characters.
    virtual void onOutput(OutputKind kind, std::string_view text) noexcept = 0;

    /// The program has ended, and nothing else is told after this.
    /// @param end How.
    virtual void onEnded(ProgramEnd const& end) noexcept = 0;
};

/// A program under the debugger.
///
/// Its functions are called on one thread at a time, and none of them waits for the program, but for the
/// destructor. Destroying it ends the program and the commands it waits for; if the program had been started
/// and had not ended, onEnded() comes before the destructor returns.
class IDebugSession
{
  public:
    IDebugSession() = default;
    IDebugSession(IDebugSession const&) = delete;
    IDebugSession(IDebugSession&&) = delete;
    IDebugSession& operator=(IDebugSession const&) = delete;
    IDebugSession& operator=(IDebugSession&&) = delete;
    virtual ~IDebugSession() = default;

    /// Sets the breakpoints of a file, instead of those it had. At any time, also while the program runs.
    /// @param file The file, as the editor calls it.
    /// @param wanted The breakpoints. Two can lead to the same line with code; both have it then, and the
    ///               program stops if one of them says so. One that was there before goes on counting.
    /// @return One for each of @p wanted, in their order.
    [[nodiscard]] virtual std::vector<Breakpoint> setBreakpoints(
        std::filesystem::path const& file, std::span<WantedBreakpoint const> wanted) = 0;

    /// Starts the program.
    /// @return Nothing, or AlreadyStarted.
    [[nodiscard]] virtual std::expected<void, Refusal> start() = 0;

    /// Lets the stopped program go on. Every VariablesId ends.
    /// @param kind How.
    /// @return Nothing, or NotStopped.
    [[nodiscard]] virtual std::expected<void, Refusal> resume(ResumeKind kind) = 0;

    /// Asks a running program to stop at the next line; onStopped() tells when it has. While it waits for a
    /// command or for time to pass, it stops only behind that. Does nothing if the program does not run.
    virtual void pause() = 0;

    /// Asks the program to end, as Ctrl-C does, whether it runs or is stopped; its cleanup still runs. The
    /// second time it ends without. onEnded() tells when it has. Does nothing if it has not been started, or
    /// has ended.
    virtual void terminate() = 0;

    /// The call stack of the stopped program.
    /// @param first The first frame wanted, 0 being the innermost.
    /// @param count How many at most.
    /// @return The frames, none past the last one; or NotStopped.
    [[nodiscard]] virtual std::expected<StackPage, Refusal> stack(uint32_t first, uint32_t count) = 0;

    /// The groups of variables that a frame can use.
    /// @param frame The frame, 0 being the innermost.
    /// @return The groups, in the order to show them; none for a frame without a place. NotStopped or
    ///         NoSuchFrame.
    [[nodiscard]] virtual std::expected<std::vector<Scope>, Refusal> scopes(uint32_t frame) = 0;

    /// Computes an expression with the names that a frame can use. It is allowed what has no effects and
    /// ends, so the program does not notice. A check that fails in it is an answer, too.
    /// @param frame The frame, 0 being the innermost.
    /// @param expression The expression, as in the source.
    /// @return Its value, named as it was written; or why there is none, for a person.
    [[nodiscard]] virtual std::expected<Variable, std::string> evaluate(uint32_t frame,
                                                                        std::string_view expression) = 0;

    /// Some variables of a scope, or parts of a value.
    /// @param group Which.
    /// @param first The first one wanted, counted from 0.
    /// @param count How many at most.
    /// @return Them, in the order of the source; none past the last one. NotStopped or NoSuchVariables, also
    ///         for NoVariables.
    [[nodiscard]] virtual std::expected<std::vector<Variable>, Refusal> variables(VariablesId group,
                                                                                  uint32_t first,
                                                                                  uint32_t count) = 0;
};

/// Makes programs ready to run under the debugger.
class IDebugLauncher
{
  public:
    IDebugLauncher() = default;
    IDebugLauncher(IDebugLauncher const&) = delete;
    IDebugLauncher(IDebugLauncher&&) = delete;
    IDebugLauncher& operator=(IDebugLauncher const&) = delete;
    IDebugLauncher& operator=(IDebugLauncher&&) = delete;
    virtual ~IDebugLauncher() = default;

    /// Checks and compiles a program, and runs nothing of it.
    /// @param options What to run.
    /// @param events Hears what the program does; must outlive the session.
    /// @return The session, whose program waits for start(). Or why there is none, such as the mistakes in
    ///         the source, each in one line with its place.
    [[nodiscard]] virtual std::expected<std::unique_ptr<IDebugSession>, std::vector<std::string>> launch(
        LaunchOptions const& options, IDebugEvents& events) = 0;
};

} // namespace endo::debugger
