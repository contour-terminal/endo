// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

/// The enumerations here name the i32 numbers that the module, its host and generated code exchange.
namespace endo::runtime
{

/// The runtime module: the WebAssembly module every compiled program is linked against. Its source,
/// module/runtime.wat, documents what it exports; it is assembled when endo is built.
/// @return The module's bytes, valid for as long as the process runs.
[[nodiscard]] std::span<std::byte const> runtimeModule() noexcept;

/// The runtime module as machine code, an object of Isoline that module/Precompile.cpp made when endo was
/// built. It holds the module's bytes, too.
/// @return The object, valid for as long as the process runs; empty if there is none, see precompilation().
[[nodiscard]] std::span<std::byte const> precompiledRuntimeModule() noexcept;

/// What programs with threads or locks need beside the runtime module: module/threads.wat. It imports from
/// that one.
/// @return The module's bytes, valid for as long as the process runs.
[[nodiscard]] std::span<std::byte const> threadsModule() noexcept;

/// The same as machine code, see precompiledRuntimeModule().
/// @return The object, valid for as long as the process runs; empty if there is none.
[[nodiscard]] std::span<std::byte const> precompiledThreadsModule() noexcept;

/// Blocks of linear memory, which all threads of a program share: module/memory.wat.
/// @return The module's bytes, valid for as long as the process runs.
[[nodiscard]] std::span<std::byte const> memoryModule() noexcept;

/// The same as machine code, see precompiledRuntimeModule().
/// @return The object, valid for as long as the process runs; empty if there is none.
[[nodiscard]] std::span<std::byte const> precompiledMemoryModule() noexcept;

/// What programs with a `Buffer` need: module/buffers.wat. It imports from memoryModule().
/// @return The module's bytes, valid for as long as the process runs.
[[nodiscard]] std::span<std::byte const> buffersModule() noexcept;

/// The same as machine code, see precompiledRuntimeModule().
/// @return The object, valid for as long as the process runs; empty if there is none.
[[nodiscard]] std::span<std::byte const> precompiledBuffersModule() noexcept;

/// Objects with a count of their users, for the engine without a garbage collector: module/heap.wat. It
/// imports from memoryModule().
/// @return The module's bytes, valid for as long as the process runs.
[[nodiscard]] std::span<std::byte const> heapModule() noexcept;

/// The same as machine code, see precompiledRuntimeModule().
/// @return The object, valid for as long as the process runs; empty if there is none.
[[nodiscard]] std::span<std::byte const> precompiledHeapModule() noexcept;

/// What generic code does with those objects, such as comparing them: module/counted.wat. It imports from
/// heapModule().
/// @return The module's bytes, valid for as long as the process runs.
[[nodiscard]] std::span<std::byte const> countedModule() noexcept;

/// The same as machine code, see precompiledRuntimeModule().
/// @return The object, valid for as long as the process runs; empty if there is none.
[[nodiscard]] std::span<std::byte const> precompiledCountedModule() noexcept;

/// What programs with a `Buffer` need if their values are counted: module/countedBuffers.wat. It imports
/// from memoryModule() and heapModule().
[[nodiscard]] std::span<std::byte const> countedBuffersModule() noexcept;

/// The same as machine code, see precompiledRuntimeModule().
/// @return The object, valid for as long as the process runs; empty if there is none.
[[nodiscard]] std::span<std::byte const> precompiledCountedBuffersModule() noexcept;

/// What programs with threads need if their values are counted: module/countedThreads.wat. It imports from
/// threadsModule(), countedModule() and heapModule().
[[nodiscard]] std::span<std::byte const> countedThreadsModule() noexcept;

/// The same as machine code, see precompiledRuntimeModule().
/// @return The object, valid for as long as the process runs; empty if there is none.
[[nodiscard]] std::span<std::byte const> precompiledCountedThreadsModule() noexcept;

/// What the build made of these modules as machine code.
enum class Precompilation : uint8_t
{
    Done = 0,          ///< The functions above hold the code.
    CrossCompiled = 1, ///< There is none: the build tool compiles only for the machine it runs on.
    /// There is none: the machine that built endo lacks some of FixedCpuFeatures.
    BuildCpuLacksFeatures = 2,
    Failed = 3, ///< There is none, though there should be: Isoline could not compile the module.
};

/// @return Why precompiledRuntimeModule() holds code, or none.
[[nodiscard]] Precompilation precompilation() noexcept;

/// How a program ended: the first result of the runtime module's `enter`. A trap is none of these: the call
/// of `enter` itself fails.
///
/// The other two results depend on it, and are 0 where nothing is said.
enum class EndingKind : uint8_t
{
    Returned = 0, ///< It returned.
    /// It threw `failure`; the results are the module number and the mark number, or RuntimeModuleNumber and
    /// a RuntimeCheck.
    Failure = 1,
    Exit = 2,      ///< It threw `exit`; the first result is the exit code.
    Cancelled = 3, ///< It threw `cancelled`, because of Ctrl-C or since nobody reads the output.
    Foreign = 4,   ///< It threw an exception the runtime module does not define.
    /// An `exitWith` left the top-level statements of a session; the first result is the exit code, and
    /// `take_last_words` has the text.
    Failed = 5,
};

/// What the runtime module's `debugged_kind` says of a value.
enum class DebuggedKind : uint8_t
{
    EmptyList = 0, ///< The empty list, which is null.
    List = 1,      ///< Any other list: a cell with an element and the rest.
    Text = 2,      ///< A string.
    Ref = 3,       ///< A `ref`, whose first field is the content.
    Object = 4,    ///< A tuple, a record or a case; `debugged_fields` gives its fields.
    Simple = 5,    ///< Anything else, which `debugged_text` has a text for.
};

/// The module number in a `failure` that the runtime module throws itself.
inline constexpr auto RuntimeModuleNumber = int32_t { -1 };

/// What the runtime module checks itself, as nothing in the tree has a mark for it.
enum class RuntimeCheck : uint8_t
{
    LazyNeedsItself = 0, ///< The body of a lazy value forces that value.
    ValueReleased = 1,   ///< A value of a prompt command is read that the shell has released.
    LockBroken = 2,      ///< A lock is taken although a change to it was stopped in the middle.
    LockOrder = 3,       ///< A lock is taken while the thread holds one whose level is not lower.
    LockLevel = 4,       ///< A lock is made with a level that is out of range.
};

/// @param module The module number in a `failure`.
/// @param check The number of the check there.
/// @return What users read about it; nothing if it is no check of the runtime module.
[[nodiscard]] std::optional<std::string_view> describeRuntimeCheck(int32_t module, int32_t check) noexcept;

/// What the program is doing when it asks for Ctrl-C: the parameter of the host function `host.poll`.
enum class InterruptPhase : uint8_t
{
    Running = 0, ///< No cleanup is running.
    /// An exception ends the program's normal run, and the first cleanup after it starts now. A press seen
    /// here is older than the cleanup and belongs to what stopped the program, so the host forgets it and
    /// answers GoOn.
    UnwindingStart = 1,
    Cleanup = 2, ///< A cleanup is running.
};

/// What the program is to do now: the result of the host function `host.poll`. An answer that the phase does
/// not allow ends the program with a trap.
enum class InterruptAnswer : uint8_t
{
    GoOn = 0,             ///< Go on.
    Cancel = 1,           ///< Throw `cancelled`. Only while Running.
    Abandon = 2,          ///< Trap, so that not even cleanup goes on.
    StopAfterCleanup = 3, ///< Go on, and throw `cancelled` after the cleanup unless the program is being
                          ///< stopped already. Only during Cleanup.
};

/// What the number of a property of the shell stands for: a parameter of the host functions
/// `prompt_set_number` and `prompt_get_number`.
enum class PropertyNumber : uint8_t
{
    Bool = 0,    ///< A `bool`: 0 or 1.
    Integer = 1, ///< An `i64`.
    Case = 2,    ///< The number of a case of a union, in the order of declaration.
};

/// The built-in functions of commands: the first parameter of the host function `host.command_text`.
enum class CommandFunction : uint8_t
{
    Quote = 0,   ///< `Command.quote`
    Home = 1,    ///< `Command.home`
    EndLine = 2, ///< `Command.endLine`
};

/// What kind of value an object is: the field `kind` of its descriptor.
enum class ObjectKind : uint8_t
{
    Tuple = 0,  ///< A tuple.
    Record = 1, ///< A declared record.
    Case = 2,   ///< A case of a declared union, of an option or of a result.
    // The records of the module `builtin` that are printed in a way of their own.
    Size = 3,     ///< A Size.
    TimeSpan = 4, ///< A TimeSpan.
    DateTime = 5, ///< A DateTime.
    FileMode = 6, ///< A FileMode.
    Markdown = 7, ///< A Markdown.
    Opaque = 8,   ///< A value without visible parts, such as an open file: its number in a table of the host.
};

} // namespace endo::runtime
