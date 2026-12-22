// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <span>
#include <string>
#include <variant>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>

/// What the tests that run WebAssembly share.
namespace endo::runtime::testing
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

/// Loads a module; skips the test where @p engine cannot run on this machine.
/// @param engine The engine.
/// @param bytes The module.
/// @return The loaded module.
[[nodiscard]] inline isoline::api::Module loadOrSkip(isoline::api::Engine& engine,
                                                     std::span<std::byte const> bytes)
{
    namespace api = isoline::api;
    auto module = engine.load(bytes);
    if (!module && std::holds_alternative<api::EngineUnavailable>(module.error()))
        SKIP(api::describe(module.error()));
    INFO((module ? std::string {} : api::describe(module.error())));
    REQUIRE(module.has_value());
    return *module;
}

} // namespace endo::runtime::testing
