// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Clock.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <codegen/CompiledModule.hpp>
#include <commands/Pipeline.hpp>
#include <isoline/api/Types.hpp>
#include <runtime/DebugAccess.hpp>
#include <runtime/Host.hpp>
#include <runtime/HostFunctions.hpp>
#include <runtime/Interrupts.hpp>
#include <runtime/SharedModule.hpp>
#include <runtime/Threads.hpp>
#include <runtime/Values.hpp>
#include <typedtree/Tree.hpp>

namespace isoline::debug
{
class Debugger;
} // namespace isoline::debug

namespace endo::runtime
{

/// The program ran to its end.
struct Completed
{
    bool operator==(Completed const&) const = default;
};

/// A check failed.
struct Failure
{
    std::string file; ///< The file it is in; empty for a command typed at the prompt.
    /// The prompt command it is in, which can be an earlier one than that which ran; empty for a file that is
    /// none.
    std::string session;
    typedtree::MarkKind kind;     ///< What was checked.
    typedtree::SourceRange range; ///< The place.
    bool operator==(Failure const&) const = default;
};

/// A check failed that has no mark in the tree, so its place is not known.
struct RuntimeFailure
{
    std::string message; ///< What is wrong.
    bool operator==(RuntimeFailure const&) const = default;
};

/// An `Error` or a `None` left the top-level statements of a session with a name. The command failed, and the
/// shell goes on. In every other tree this is an Exited, and the program has printed the message.
struct Failed
{
    int code;            ///< The exit code.
    std::string message; ///< What a script would have printed, without the line end; can be empty.
    /// Whether that is only the exit code of a command that ran, which has normally said itself what is
    /// wrong.
    bool hasSpoken = false;
    bool operator==(Failed const&) const = default;
};

/// The program ended itself.
struct Exited
{
    int code; ///< The exit code.
    bool operator==(Exited const&) const = default;
};

/// The program was ended by Ctrl-C.
struct Cancelled
{
    bool operator==(Cancelled const&) const = default;
};

/// The program was stopped because nobody reads its output any more. Its cleanup has run.
struct NobodyReads
{
    bool operator==(NobodyReads const&) const = default;
};

/// A call reached its time limit, which ended the function and what it had started. If its cleanup took too
/// long as well, that was abandoned.
struct LimitReached
{
    bool operator==(LimitReached const&) const = default;
};

/// The program was stopped on the spot, without its cleanup: it ran out of memory or stack, or the user
/// abandoned the cleanup.
struct Abandoned
{
    std::string reason; ///< Why.
    bool operator==(Abandoned const&) const = default;
};

/// How a program ended. LimitReached is only for calls of kept functions, and NobodyReads only for programs.
using Ending = std::variant<Completed,
                            Failure,
                            RuntimeFailure,
                            Failed,
                            Exited,
                            Cancelled,
                            NobodyReads,
                            LimitReached,
                            Abandoned>;

/// A definition that a prompt command exports.
struct DefinitionName
{
    std::string session; ///< The name of the prompt command.
    std::string name;    ///< What later ones import it as, such as `x` or `x:2`.
};

/// How a call of a kept function ended.
/// @tparam Result What it returns.
template <typename Result>
struct CallResult
{
    Ending ending;               ///< Completed if it returned.
    std::optional<Result> value; ///< What it returned, exactly if it did.
    std::string errors;          ///< The start of what it and its commands wrote as errors.
};

/// How a session runs programs.
enum class EngineKind : uint8_t
{
    Compiled,    ///< As machine code.
    Interpreter, ///< With an interpreter, which works everywhere.
};

/// When a session collects garbage.
enum class GarbageCollection : uint8_t
{
    WhenNeeded,
    /// Also at every call of a host function, checking that it leaves no handle behind. For tests.
    AtHostCalls,
};

/// The limits of a session's store if nothing else is asked for. Modules are never unloaded, so there have to
/// be many instances.
/// @return The limits.
[[nodiscard]] inline isoline::api::StoreLimits defaultLimits()
{
    return isoline::api::StoreLimits { .maxInstances = 1'000'000 };
}

/// How to create a session.
struct SessionOptions
{
    /// The engine; if none is given, Compiled where this machine can do that, else Interpreter.
    std::optional<EngineKind> engine;
    isoline::api::StoreLimits limits = defaultLimits();               ///< The limits of the store.
    GarbageCollection collectGarbage = GarbageCollection::WhenNeeded; ///< When to collect garbage.
    /// The system for its programs; must outlive the session. Without it, programs that use such functions
    /// cannot be linked.
    natives::Library* library = nullptr;
    /// Measures the time limit of calls; must outlive the session.
    core::IClock const* clock = &core::defaultSteadyClock();
    std::vector<HostFunction> moreHostFunctions; ///< Host functions besides hostFunctions(). For tests.
    /// What running commands needs. Without it, Session::run() returns an error once a program comes to a
    /// `command`. Everything it refers to must outlive the session. The session answers `takeInterrupt`
    /// itself, by the rules of Interrupts.
    ///
    /// Whoever runs programs with commands has to call commands::ignoreClosedPipes() before.
    std::optional<commands::Services> commands = std::nullopt;
    /// The properties of the shell; must outlive the session. Without it, programs that use one are faulty.
    ShellProperties* properties = nullptr;
    /// Shows the values of the prompt; must outlive the session. Without it, they are printed as text.
    ValueDisplay* display = nullptr;
    /// Stops the programs; must outlive the session. With it they run with an interpreter, whatever `engine`
    /// says, and much slower.
    isoline::debug::Debugger* debugger = nullptr;
};

class ProgramMemory;
struct ThreadSession;

/// Links compiled modules into one Isoline store and runs them. A shell has one for the prompt, which can
/// live for weeks, and one for each script.
///
/// A session belongs to the thread that created it: only that thread may use, move and destroy it, as the
/// store is prepared for that thread and the size of its stack. The host is called on it as well.
class Session
{
  public:
    /// Creates a session without modules.
    /// @param options How to run programs.
    /// @param host The session's surroundings; must outlive the session.
    /// @return The session; or why programs cannot be run that way here.
    [[nodiscard]] static std::expected<Session, std::string> create(SessionOptions const& options,
                                                                    Host& host);

    Session(Session&& other) noexcept;
    Session& operator=(Session&& other) noexcept;
    Session(Session const&) = delete;
    Session& operator=(Session const&) = delete;
    ~Session();

    /// Links a module and runs its program, the export `main`.
    ///
    /// The module can import
    /// - from `runtime`: what the runtime module exports,
    /// - from `host`: the host functions,
    /// - from `module`: `number`, a constant i32, the number of the module in this session, which it throws
    ///   `failure` with,
    /// - from an earlier module, by the name of that: what it exports.
    ///
    /// Later modules can import from this one if it has a name and its program ran to its end. If that ended
    /// in another way, the name stays free, so that the module can be run again once it is corrected.
    ///
    /// That is different for a prompt command, a session with a name: later ones can import from it however
    /// it ended, but only what definitions() lists. What outlives it stays open until close().
    ///
    /// The session stays usable whatever happens. A host must not call this while a program runs.
    /// @param module The module. Its name must not be that of an earlier one, nor `runtime`, `host` or
    ///               `module`.
    /// @return How the program ended; or why it could not be run, or not be run properly. That is the fault
    ///         of the module or of the host, not of the user's program.
    [[nodiscard]] std::expected<Ending, std::string> run(codegen::CompiledModule module);

    /// The same for a module that other sessions use too. It is loaded only once for all of them.
    /// @param module The module.
    /// @return How its program ended; or why it could not be run.
    [[nodiscard]] std::expected<Ending, std::string> run(SharedModule const& module);

    /// Says which definitions of a prompt command count once it has ended: the exported values that got their
    /// value, and the exported functions that can use only such values.
    /// @return Their numbers in the tree given to run() last, in ascending order; nothing if that was not a
    ///         prompt command, or if it could not be run at all, so that its types do not count either. Valid
    ///         until the next program. A trap can end a command before its first definition; then this is an
    ///         empty list, and isLoaded() is true for its name. If the command could not be run, it is false.
    [[nodiscard]] std::optional<std::span<typedtree::BindingId const>> definitions() const noexcept;

    /// @return The text of the `Error` that had left the statements of the prompt command run or closed last,
    ///         when its cleanup ended it in another way, such as by a failed check or a trap. Its ending does
    ///         not say so, and nothing has printed it: only the shell knows what to show. Empty if there was
    ///         none. Valid until the next program.
    [[nodiscard]] std::string const& droppedMessage() const noexcept;

    /// Lets go of the values of definitions that nothing can use any more, so that their memory can be
    /// reused. Whoever calls this has to know that: a value that is read all the same fails a check. Must not
    /// be called while a program runs.
    /// @param definitions The definitions. Ignored are functions, numbers, names that there are not, or not
    /// any
    ///                    more, and resources that close() has still to close.
    void release(std::span<DefinitionName const> definitions);

    /// Sets what `$?` is for the programs that run from now on; 0 at first. The session does not change it by
    /// itself.
    /// @param code The exit code.
    void setLastExitCode(int code) noexcept;

    /// Sets what commands know about the terminal from now on, such as after its window has another size.
    /// Must not be called while a program runs. Does nothing if the session cannot run commands.
    /// @param terminal The terminal.
    void setTerminal(commands::TerminalProperties terminal) noexcept;

    /// @param name The name of a module or prompt command.
    /// @return Whether later ones can import from it.
    [[nodiscard]] bool isLoaded(std::string_view name) const;

    /// Closes what outlives a prompt command, the last first. This is like running a program. The session
    /// does not do it by itself, not even when it is destroyed.
    /// @param name The name of the prompt command.
    /// @param presses Whether Ctrl-C during the close() before counts. If that was abandoned, this closes
    ///                nothing and ends in the same way.
    /// @return As run() does; Completed if nothing is open, also if this was called before.
    [[nodiscard]] std::expected<Ending, std::string> close(
        std::string_view name, Interrupts::Presses presses = Interrupts::Presses::Forgotten);

    /// @return The functions that programs have set as properties of the shell, by the name of the property,
    /// for
    ///         call(). They live as long as somebody has them, but not longer than the session. Valid until
    ///         the next program or call.
    [[nodiscard]] ShellFunctions const& shellFunctions() const noexcept;

    /// Replaces all of them, such as by those from before a directory config. Must not be called while a
    /// program runs.
    /// @param functions Some that shellFunctions() of this session returned.
    void setShellFunctions(ShellFunctions functions) noexcept;

    /// @return The functions that programs have set to complete the arguments of commands, by command. As
    ///         shellFunctions().
    [[nodiscard]] ShellFunctions const& completers() const noexcept;

    /// Replaces all of them. As setShellFunctions().
    /// @param functions Some that completers() of this session returned.
    void setCompleters(ShellFunctions functions) noexcept;

    /// Finds the function that a program has set to complete the arguments of a command.
    /// @param command The command.
    /// @return The function, for call(); null if there is none. Valid until the next program or call.
    [[nodiscard]] isoline::api::OwnedRoot const* completer(std::string_view command) const;

    /// @return What a debugger needs to look at the values of this session's programs.
    [[nodiscard]] DebugAccess debugAccess() const;

    /// Links a module with those that this session has, and runs nothing of it. For a debugger, also while a
    /// program is paused: the functions of the module can then be called as the ones of that program.
    /// Nothing can import from it, and it stays as long as the session.
    /// @param module The module.
    /// @return Its instance; or why it cannot be linked, such as a module that has not run.
    [[nodiscard]] std::expected<isoline::api::Instance, std::string> instantiateBeside(
        SharedModule const& module);

    /// To be called within undisturbed().
    /// @param error How a call of a function of instantiateBeside() ended.
    /// @return That for a person.
    [[nodiscard]] std::string reasonOf(isoline::api::CallError const& error) const;

    /// Runs @p look, which calls such functions, and keeps what is known of Ctrl-C for the program as it is.
    /// @param limit How long those may take, as for a program with a time limit.
    /// @param look What to do.
    void undisturbed(std::chrono::milliseconds limit, std::function<void()> const& look);

    /// Calls a function value that is kept alive, once the program that made it has ended. This is like
    /// running a program: it can end in all the same ways, and the same must not be done while it runs.
    ///
    /// Nobody watches such a function, so nothing that it or its commands print gets out, and they have no
    /// input and no job control. Ctrl-C ends it together with all programs that it has started. If it is
    /// stopped without its cleanup, the files that it has opened are closed, but no others.
    ///
    /// It may change the shell like any program: `cd`, `Env.set` and `clip` work.
    /// @tparam Result What it returns: a type that Values.hpp can read.
    /// @param function The function, of this session.
    /// @param limit How long it may take. Then it ends as after Ctrl-C, but with LimitReached, and its
    /// cleanup
    ///              has Interrupts::CleanupLimit. Programs that do not end when they are asked to get
    ///              platform::EndPatience on top. A native function that never asks whether to stop, such as
    ///              one that reads a file, is not interrupted.
    /// @param arguments Its arguments: types that Values.hpp can write.
    /// @return How it ended and what it returned; or why it could not be called properly, which is not the
    /// fault
    ///         of the user's program.
    template <typename Result, typename... Arguments>
    [[nodiscard]] std::expected<CallResult<Result>, std::string> call(isoline::api::OwnedRoot const& function,
                                                                      std::chrono::milliseconds limit,
                                                                      Arguments const&... arguments)
    {
        auto value = std::optional<Result> {};
        try
        {
            auto called = callKept(function,
                                   limit,
                                   describeArguments(arguments...),
                                   [&](ValueReader const& reader, isoline::api::Value const& returned) {
                                       value.emplace(Crossing<Result>::readGeneric(reader, returned));
                                   });
            if (!called)
                return std::unexpected { called.error() };
            return CallResult<Result> { .ending = std::move(called->ending),
                                        .value = std::move(value),
                                        .errors = std::move(called->errors) };
        }
        catch (std::bad_alloc const&)
        {
            return CallResult<Result> { .ending = Abandoned { .reason = "out of memory" },
                                        .value = {},
                                        .errors = {} };
        }
    }

    /// Says how other threads get a session with the same modules as this one, for `Thread` in programs.
    /// Without it, a program does everything on this thread.
    /// @param make Makes such a session on the thread that calls it. It gets the surroundings of the new
    /// session,
    ///             which outlive it. Must be good for as long as this session.
    void provideThreads(std::function<std::expected<ThreadSession, std::string>(Host&)> make);

    /// @return The memory for the buffers of its programs, which does not have to exist yet. Never null.
    [[nodiscard]] std::shared_ptr<ProgramMemory> const& memory() const noexcept;

    /// Uses the memory of the session that starts threads. The buffers of its programs are there, and modules
    /// find it when they are linked, so this has to come before the first of them.
    /// @param memory See memory().
    void useMemory(std::shared_ptr<ProgramMemory> memory) noexcept;

    /// @return How the session runs programs.
    [[nodiscard]] EngineKind engine() const noexcept;

    /// Fills the memory of counted values from now on when they are freed, and looks for circles of them very
    /// often. So a program that uses one after its end does something wrong at once. For tests.
    [[nodiscard]] std::expected<void, std::string> fillFreedObjects();

    /// How many counted values its programs have left, see heap.wat. Those that wait to be freed, or only
    /// reach themselves, are freed first. For tests: where nothing is counted, there are none.
    [[nodiscard]] std::expected<uint32_t, std::string> countedObjects();

    /// @return Why the session interprets although no engine was asked for: why it could not compile. Empty
    ///         if it compiles, or if the interpreter was asked for. Valid as long as the session.
    [[nodiscard]] std::string_view interpretedBecause() const noexcept;

  private:
    struct State;

    explicit Session(std::unique_ptr<State> state) noexcept;

    /// A CallResult without the value.
    struct KeptEnding
    {
        Ending ending;
        std::string errors;
    };

    /// See call(). @p read gets what the function returned, if it did.
    [[nodiscard]] std::expected<KeptEnding, std::string> callKept(
        isoline::api::OwnedRoot const& function,
        std::chrono::milliseconds limit,
        std::string const& arguments,
        std::function<void(ValueReader const&, isoline::api::Value const&)> const& read);

    /// See ThreadWorker::call().
    [[nodiscard]] ThreadEnding callCopied(std::shared_ptr<ThreadFunction const> const& function,
                                          std::string const& argument);

    friend class SessionWorker;

    std::unique_ptr<State> _state; ///< Null only after a move.
};

/// A session for another thread, with what it needs.
struct ThreadSession
{
    std::shared_ptr<void> system; ///< Outlives the session; may be null.
    Session session;              ///< The session, which has all modules but runs nothing.
};

} // namespace endo::runtime
