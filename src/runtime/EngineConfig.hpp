// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <isoline/api/Engine.hpp>

namespace endo::runtime
{

/// The configuration of an engine of kind @p engine. Compiled code may use only the CPU features the
/// embedder names: here, all this machine has.
/// @param engine The kind of engine.
/// @return Its configuration.
[[nodiscard]] inline isoline::api::EngineConfig configFor(isoline::api::ExecutionEngine engine)
{
    namespace api = isoline::api;
    if (engine == api::ExecutionEngine::Compiled)
        return api::EngineConfig { .features = api::compiledFeatures(),
                                   .engine = engine,
                                   .cpuFeatures = api::HostCpuFeatureProbe {}.features() };
    return api::EngineConfig { .engine = engine };
}

} // namespace endo::runtime
