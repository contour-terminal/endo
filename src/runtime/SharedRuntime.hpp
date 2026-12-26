// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <runtime/EmbeddedCode.hpp>

namespace endo::runtime
{

/// The runtime module, loaded for everything in this process that runs it with one kind of engine. To compile
/// it takes longer than anything else that a session does at its start, so the machine code in endo is used
/// if it fits this machine.
struct SharedRuntime
{
    /// Loads the module.
    /// @param kind The kind of engine.
    /// @param debugCode Whether a debugger can stop what it runs, see configFor().
    explicit SharedRuntime(isoline::api::ExecutionEngine kind,
                           isoline::api::DebugCode debugCode = isoline::api::DebugCode::Omitted);

    CodeOrigin code = CodeOrigin::MadeNow; ///< Where the machine code comes from.
    isoline::api::Engine
        engine; ///< What loaded it: a store of any engine with this configuration can use it.
    /// The module, which never changes; or why it cannot be loaded.
    std::expected<isoline::api::Module, isoline::api::LoadError> module;
};

/// Finds the runtime module, which the first caller loads. Any thread may call this.
/// @param kind The kind of engine.
/// @param debugCode Whether a debugger can stop what it runs, see configFor(). Such a module is another one,
///                  which is only loaded when somebody asks for it.
/// @return The module, valid until the process ends.
[[nodiscard]] SharedRuntime const& sharedRuntime(
    isoline::api::ExecutionEngine kind, isoline::api::DebugCode debugCode = isoline::api::DebugCode::Omitted);

/// The modules beside the runtime module, which are only loaded for programs that need them.
enum class RuntimePart : uint8_t
{
    Memory,         ///< memoryModule()
    Buffers,        ///< buffersModule()
    Heap,           ///< heapModule(), which has no machine code of its own yet
    Counted,        ///< countedModule(), which has none either
    CountedBuffers, ///< countedBuffersModule(), without machine code, too
    CountedThreads, ///< countedThreadsModule(), the same
    Threads,        ///< threadsModule()
};

/// @param name The name under which modules import from it, such as "threads".
/// @return The part with that name, if there is one.
[[nodiscard]] std::optional<RuntimePart> runtimePartNamed(std::string_view name) noexcept;

/// Finds such a module, which the first caller loads. Any thread may call this.
/// @param part Which one.
/// @param kind The kind of engine.
/// @param debugCode See sharedRuntime().
/// @return The module, valid until the process ends; or why it cannot be loaded.
[[nodiscard]] std::expected<isoline::api::Module, isoline::api::LoadError> const& sharedPart(
    RuntimePart part,
    isoline::api::ExecutionEngine kind,
    isoline::api::DebugCode debugCode = isoline::api::DebugCode::Omitted);

} // namespace endo::runtime
