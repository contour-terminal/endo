// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <codegen/CompiledModule.hpp>
#include <commands/Pipeline.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/Types.hpp>
#include <runtime/Interrupts.hpp>
#include <runtime/Locks.hpp>
#include <runtime/ProgramMemory.hpp>
#include <runtime/SessionHost.hpp>
#include <runtime/ShellProperties.hpp>
#include <runtime/Threads.hpp>
#include <runtime/ValueDisplay.hpp>

namespace endo::runtime
{

namespace natives
{
    class Library;
} // namespace natives

/// `(ref array)`, which every array type fits: the type of a host function cannot name one of a module.
inline constexpr auto AnyArray = isoline::api::ValueType {
    .kind = isoline::api::ValueKind::Ref,
    .nullable = isoline::binary::Nullable::No,
    .heap = { .kind = isoline::binary::AbstractHeapType::Array },
};

/// The functions of the runtime module that host functions call. Known once it is instantiated, before any
/// program runs.
struct RuntimeCalls
{
    isoline::api::FuncAddr callDescribed = 0; ///< `call_described`.
    isoline::api::FuncAddr obey = 0;          ///< `obey`.
    isoline::api::FuncAddr phase = 0;         ///< `phase`.
    isoline::api::FuncAddr callCopied = 0;    ///< `call_copied`.
};

/// What a module exports for a function that goes to threads, see LoweringThreads.cpp.
struct ThreadPlace
{
    isoline::api::Function make; ///< Makes the function of what it uses from outside.
    isoline::api::Value kinds;   ///< The kinds of objects that can cross.
};

/// The function for threads that a session made last. It is likely to be the next one as well.
struct MadeFunction
{
    std::shared_ptr<ThreadFunction const> function; ///< Which one; null if there is none.
    std::optional<isoline::api::OwnedRoot> value;   ///< Its value.
};

/// Function values by a name, such as that of the property of the shell that they were set as. They live
/// after the program that made them, as long as somebody has them.
using ShellFunctions = std::map<std::string, std::shared_ptr<isoline::api::OwnedRoot const>, std::less<>>;

/// Whether a host function keeps values of programs when it has returned.
enum class Handles : uint8_t
{
    Released, ///< It does not, so a handle left behind is a mistake.
    Kept,     ///< It can.
};

/// What the host functions of a session work with. All of it outlives them.
struct HostServices
{
    isoline::api::Store& store; ///< The store of the program that calls.
    SessionHost& host;          ///< The session's surroundings.
    Interrupts& interrupts;     ///< The rules for Ctrl-C.
    std::string& complaint;     ///< Why a host function failed; see hostFailure().
    /// Describes a failed check by the number of its module and of its mark there: place and kind.
    std::function<std::string(int32_t module, int32_t mark)> const& describeFailure;
    RuntimeCalls const& calls;      ///< The functions to call back.
    ShellFunctions& completers;     ///< The functions that complete arguments, by command.
    std::vector<uint32_t>& defined; ///< The top-level values that got their value in this run, by number.
    int const& lastExitCode;        ///< `$?`.
    std::string& spokenError;    ///< The message of the last command that failed, if it has spoken; or empty.
    ShellProperties* properties; ///< The properties of the shell; null if the session has none.
    natives::Library* library;   ///< The system; null if the session has none.
    ValueDisplay* display;       ///< Shows values of the prompt; null if they are printed as text.
    ShellFunctions& shellFunctions; ///< What programs have given to the shell to call.
    /// Finds what is constant in a table that a program shows, as findCommand; null if there is none.
    std::function<codegen::TableDescription const*(int32_t module, int32_t table)> const& findTable;
    /// Finds what is constant in a `command` by the number of its module and its own there; null if there is
    /// none.
    std::function<codegen::CommandDescription const*(int32_t module, int32_t command)> const& findCommand;
    Threads& threads; ///< Runs functions on other threads.
    /// The locks of the program, for all of its threads. Never null.
    std::shared_ptr<Locks> const& locks;
    /// The memory for the buffers of the program, for all of its threads. Never null.
    std::shared_ptr<ProgramMemory> const& memory;
    HeldLocks& heldLocks;       ///< Those that this thread holds.
    MadeFunction& madeFunction; ///< The function for threads that was made last.
    /// Finds what a module exports for a function that goes to threads, by the number of the module and that
    /// of the function there. What it returns belongs to the scope of the caller.
    std::function<std::optional<ThreadPlace>(int32_t module, int32_t place)> const& findThreadPlace;
    /// What running commands needs; nothing if the session cannot run any. Its `takeInterrupt` is not used.
    std::optional<commands::Services> const& commands;
};

/// A function that programs import from the module `host`.
struct HostFunction
{
    std::string name;            ///< The name programs import it by.
    isoline::api::FuncType type; ///< Its type.
    /// Makes the function for one session. Like every host function, it must not throw.
    std::function<std::shared_ptr<isoline::api::IHostFunction>(HostServices)> make;
    Handles handles = Handles::Released; ///< Whether it keeps values.
};

/// The host functions every session has:
///
/// - `poll (phase i32) -> i32` asks for Ctrl-C: InterruptPhase and InterruptAnswer.
/// - `write (stream i32, text (ref array))` writes text, an array of i8, to a Stream.
/// - `report_failure (module i32, mark i32)` prints a check that failed during cleanup to Stream::Error.
/// - `defined (binding i32)` notes that a top-level value of a session got its value.
/// - floatFunctions(), bigintFunctions(), commandFunctions(), promptFunctions(), threadFunctions() and
///   lockFunctions().
/// @return Them.
[[nodiscard]] std::vector<HostFunction> hostFunctions();

/// Ends the program because a host function was used in a way the code generator never should: Session::run()
/// then returns an error, not an Ending.
/// @param services The session's services.
/// @param name The name of the host function.
/// @param complaint What is wrong.
/// @return What the host function is to return as its error.
[[nodiscard]] std::unexpected<isoline::api::Abrupt> hostFailure(HostServices const& services,
                                                                std::string_view name,
                                                                std::string_view complaint);

/// What makeGuarded() makes a host function of. It may throw.
using GuardedFunction = std::expected<void, isoline::api::Abrupt> (*)(HostServices const&,
                                                                      std::span<isoline::api::Value const>,
                                                                      std::span<isoline::api::Value>);

/// Makes a host function of @p run. If that throws, the program ends, and not endo.
/// @param name The name of the host function, which lives as long as the process.
/// @param run Gets the services, the arguments and where the results go.
/// @param services The session's services.
/// @return The host function.
[[nodiscard]] std::shared_ptr<isoline::api::IHostFunction> makeGuarded(std::string_view name,
                                                                       GuardedFunction run,
                                                                       HostServices services);

/// Ends the program as out of memory.
/// @return What the host function is to return as its error.
[[nodiscard]] std::unexpected<isoline::api::Abrupt> outOfMemory() noexcept;

/// Reads a text that a program passed.
/// @param store The store of the program.
/// @param array The text, an array of i8.
/// @return Its bytes; nothing if it is something else.
[[nodiscard]] std::optional<std::string> readText(isoline::api::Store& store, isoline::api::Ref const& array);

/// Makes a text that a host function returns, of the type `$string` in runtime.wat.
/// @param store The store of the program.
/// @param text The text, in UTF-8.
/// @return A new array of i8; nothing if memory ran out.
[[nodiscard]] std::optional<isoline::api::Ref> newText(isoline::api::Store& store, std::string_view text);

/// Calls a function of a program from a host function. Every host function that calls back does it with this
/// one, and returns the error it gives, whatever else it does.
///
/// It does not go through the runtime module's `enter`, which would catch the exception only for it to be
/// thrown again. So `failure`, `exit` and `cancelled` stay the runtime module's exceptions and a trap stays a
/// trap. The function may have parameters and results.
/// @param context The context of the host function.
/// @param function The function to call: the reference the program passed.
/// @param args Its arguments.
/// @param results Receives its results.
/// @return Nothing if it returned; else how it ended.
[[nodiscard]] std::expected<void, isoline::api::Abrupt> callBack(
    isoline::api::HostContext& context,
    isoline::api::Ref const& function,
    std::span<isoline::api::Value const> args = {},
    std::span<isoline::api::Value> results = {}) noexcept;

/// Makes a host function that collects garbage before each call of @p function, to find references that are
/// not kept properly. If @p function leaves a handle to an object behind, the call fails with hostFailure().
/// Only a function that returns no reference and has Handles::Released is checked for that.
/// @param function What to call; its `make` is used up.
/// @param services The session's services.
/// @return The host function.
[[nodiscard]] std::shared_ptr<isoline::api::IHostFunction> makeCollecting(HostFunction const& function,
                                                                          HostServices services);

} // namespace endo::runtime
