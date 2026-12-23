// SPDX-License-Identifier: Apache-2.0
#include <runtime/EngineConfig.hpp>
#include <runtime/RuntimeModule.hpp>
#include <runtime/SharedRuntime.hpp>

namespace endo::runtime
{

namespace api = isoline::api;

SharedRuntime::SharedRuntime(api::ExecutionEngine kind):
    engine { configFor(kind) }, module { engine.load(runtimeModule()) }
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
