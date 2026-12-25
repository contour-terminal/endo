// SPDX-License-Identifier: Apache-2.0
#include <cstddef>
#include <expected>
#include <span>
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

std::expected<api::Module, api::LoadError> const& sharedThreads(api::ExecutionEngine kind,
                                                                api::DebugCode debugCode)
{
    auto const load = [&] {
        auto code = CodeOrigin::MadeNow;
        return loadModule(
            sharedRuntime(kind, debugCode).engine, threadsModule(), precompiledThreadsModule(), kind, code);
    };
    if (kind == api::ExecutionEngine::Compiled)
    {
        static auto const compiled = load();
        return compiled;
    }
    if (debugCode == api::DebugCode::Emitted)
    {
        static auto const debugged = load();
        return debugged;
    }
    static auto const interpreted = load();
    return interpreted;
}

} // namespace endo::runtime
