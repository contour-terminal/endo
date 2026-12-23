// SPDX-License-Identifier: Apache-2.0
#include <expected>
#include <optional>
#include <utility>

#include <isoline/cache/Envelope.hpp>
#include <runtime/EngineConfig.hpp>
#include <runtime/RuntimeModule.hpp>
#include <runtime/SharedRuntime.hpp>

namespace endo::runtime
{

namespace api = isoline::api;

namespace
{

    /// Loads the machine code that is part of endo.
    /// @param engine The engine that is to run it.
    /// @return The module; nothing if there is no such code, or none that fits the engine and this machine.
    std::optional<api::Module> loadEmbedded(api::Engine const& engine)
    {
        auto const code = precompiledRuntimeModule();
        if (code.empty())
            return std::nullopt;
        // It is as trustworthy as endo itself, which holds it.
        auto const object = isoline::cache::acceptFromTrustedChannel({ code.begin(), code.end() }, {});
        if (!object)
            return std::nullopt;
        auto module = engine.loadPrecompiled(*object, {});
        return module ? std::optional { *std::move(module) } : std::nullopt;
    }

    /// Loads the runtime module, if possible as the machine code that is part of endo.
    /// @param engine The engine that is to run it.
    /// @param kind The kind of the engine.
    /// @param code Receives where the machine code comes from.
    /// @return The module; or why it cannot be loaded.
    std::expected<api::Module, api::LoadError> loadRuntime(api::Engine const& engine,
                                                           api::ExecutionEngine kind,
                                                           RuntimeCode& code)
    {
        if (kind == api::ExecutionEngine::Compiled)
        {
            if (auto embedded = loadEmbedded(engine))
            {
                code = RuntimeCode::Embedded;
                return *std::move(embedded);
            }
        }
        return engine.load(runtimeModule());
    }

} // namespace

SharedRuntime::SharedRuntime(api::ExecutionEngine kind):
    engine { configFor(kind) }, module { loadRuntime(engine, kind, code) }
{
}

SharedRuntime const& sharedRuntime(api::ExecutionEngine kind)
{
    if (kind == api::ExecutionEngine::Compiled)
    {
        static auto const compiled = SharedRuntime { api::ExecutionEngine::Compiled };
        return compiled;
    }
    static auto const interpreted = SharedRuntime { api::ExecutionEngine::Interpreter };
    return interpreted;
}

} // namespace endo::runtime
