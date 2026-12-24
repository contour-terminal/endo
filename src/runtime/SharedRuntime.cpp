// SPDX-License-Identifier: Apache-2.0
#include <expected>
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
    /// Loads the runtime module, if possible as the machine code that is part of endo.
    /// @param engine The engine that is to run it.
    /// @param kind The kind of the engine.
    /// @param code Receives where the machine code comes from.
    /// @return The module; or why it cannot be loaded.
    std::expected<api::Module, api::LoadError> loadRuntime(api::Engine const& engine,
                                                           api::ExecutionEngine kind,
                                                           CodeOrigin& code)
    {
        if (kind == api::ExecutionEngine::Compiled)
        {
            if (auto embedded = loadEmbedded(engine, precompiledRuntimeModule()))
            {
                code = CodeOrigin::Embedded;
                return *std::move(embedded);
            }
        }
        return engine.load(runtimeModule());
    }

} // namespace

SharedRuntime::SharedRuntime(api::ExecutionEngine kind, api::DebugCode debugCode):
    engine { configFor(kind, debugCode) }, module { loadRuntime(engine, kind, code) }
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

} // namespace endo::runtime
