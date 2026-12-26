// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <cstddef>
#include <expected>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

#include <runtime/EmbeddedCode.hpp>
#include <runtime/EngineConfig.hpp>
#include <runtime/RuntimeModule.hpp>
#include <runtime/SharedRuntime.hpp>

namespace endo::runtime
{

namespace api = isoline::api;

namespace
{
    /// Loads a module of the runtime, if possible as the machine code that is part of endo.
    /// @param engine The engine that is to run it.
    /// @param bytes The module.
    /// @param machineCode The same as machine code; empty if there is none.
    /// @param kind The kind of the engine.
    /// @param code Receives where the machine code comes from.
    /// @return The module; or why it cannot be loaded.
    std::expected<api::Module, api::LoadError> loadModule(api::Engine const& engine,
                                                          std::span<std::byte const> bytes,
                                                          std::span<std::byte const> machineCode,
                                                          api::ExecutionEngine kind,
                                                          CodeOrigin& code)
    {
        if (kind == api::ExecutionEngine::Compiled)
        {
            if (auto embedded = loadEmbedded(engine, machineCode))
            {
                code = CodeOrigin::Embedded;
                return *std::move(embedded);
            }
        }
        return engine.load(bytes);
    }

} // namespace

SharedRuntime::SharedRuntime(api::ExecutionEngine kind, api::DebugCode debugCode):
    engine { configFor(kind, debugCode) },
    module { loadModule(engine, runtimeModule(), precompiledRuntimeModule(), kind, code) }
{
}

SharedRuntime const& sharedRuntime(api::ExecutionEngine kind, api::DebugCode debugCode)
{
    if (kind == api::ExecutionEngine::Compiled)
    {
        static auto const compiled = SharedRuntime { api::ExecutionEngine::Compiled };
        return compiled;
    }
    if (debugCode == api::DebugCode::Emitted)
    {
        static auto const debugged =
            SharedRuntime { api::ExecutionEngine::Interpreter, api::DebugCode::Emitted };
        return debugged;
    }
    static auto const interpreted = SharedRuntime { api::ExecutionEngine::Interpreter };
    return interpreted;
}

namespace
{
    /// Where a part comes from.
    struct PartRow
    {
        RuntimePart part {};                                  ///< Which one.
        std::string_view name;                                ///< What modules import it as.
        std::span<std::byte const> (*bytes)() noexcept;       ///< The module.
        std::span<std::byte const> (*machineCode)() noexcept; ///< The same as machine code.
    };

    /// All of them, in the order of RuntimePart.
    constexpr auto PartRows = std::to_array<PartRow>({
        { .part = RuntimePart::Memory,
          .name = "memory",
          .bytes = memoryModule,
          .machineCode = precompiledMemoryModule },
        { .part = RuntimePart::Buffers,
          .name = "buffers",
          .bytes = buffersModule,
          .machineCode = precompiledBuffersModule },
        { .part = RuntimePart::Heap,
          .name = "heap",
          .bytes = heapModule,
          .machineCode = [] noexcept { return std::span<std::byte const> {}; } },
        { .part = RuntimePart::Counted,
          .name = "counted",
          .bytes = countedModule,
          .machineCode = [] noexcept { return std::span<std::byte const> {}; } },
        { .part = RuntimePart::CountedBuffers,
          .name = "counted_buffers",
          .bytes = countedBuffersModule,
          .machineCode = [] noexcept { return std::span<std::byte const> {}; } },
        { .part = RuntimePart::CountedThreads,
          .name = "counted_threads",
          .bytes = countedThreadsModule,
          .machineCode = [] noexcept { return std::span<std::byte const> {}; } },
        { .part = RuntimePart::Threads,
          .name = "threads",
          .bytes = threadsModule,
          .machineCode = precompiledThreadsModule },
    });

    using LoadedModule = std::expected<api::Module, api::LoadError>;

    /// The parts for one kind of engine, as far as somebody has asked for them.
    struct LoadedParts
    {
        std::array<std::once_flag, PartRows.size()> once;
        std::array<std::optional<LoadedModule>, PartRows.size()> modules;
    };
} // namespace

std::optional<RuntimePart> runtimePartNamed(std::string_view name) noexcept
{
    for (auto const& row: PartRows)
        if (row.name == name)
            return row.part;
    return std::nullopt;
}

std::expected<api::Module, api::LoadError> const& sharedPart(RuntimePart part,
                                                             api::ExecutionEngine kind,
                                                             api::DebugCode debugCode)
{
    // Compiled, for a debugger, and interpreted.
    static auto all = std::array<LoadedParts, 3> {};
    auto const forDebugger = debugCode == api::DebugCode::Emitted ? std::size_t { 1 } : std::size_t { 2 };
    auto& parts = all.at(kind == api::ExecutionEngine::Compiled ? 0 : forDebugger);
    auto const index = static_cast<std::size_t>(std::to_underlying(part));
    auto& loaded = parts.modules.at(index);
    std::call_once(parts.once.at(index), [&] {
        auto const& row = PartRows.at(index);
        auto code = CodeOrigin::MadeNow;
        loaded.emplace(
            loadModule(sharedRuntime(kind, debugCode).engine, row.bytes(), row.machineCode(), kind, code));
    });
    return loaded.value();
}

} // namespace endo::runtime
