// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <expected>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <variant>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Types.hpp>
#include <runtime/EngineConfig.hpp>
#include <runtime/HostFunctions.hpp>
#include <runtime/SharedRuntime.hpp>

/// What the tests that run WebAssembly share.
namespace endo::runtime::testing
{

using endo::runtime::configFor;

/// Unpacks a loaded module; skips the test if the engine cannot run on this machine.
/// @param module What the engine returned.
/// @return The module.
[[nodiscard]] inline isoline::api::Module requireOrSkip(
    std::expected<isoline::api::Module, isoline::api::LoadError> const& module)
{
    namespace api = isoline::api;
    if (!module && std::holds_alternative<api::EngineUnavailable>(module.error()))
        SKIP(api::describe(module.error()));
    INFO((module ? std::string {} : api::describe(module.error())));
    REQUIRE(module.has_value());
    return *module;
}

/// Loads a module; skips the test where @p engine cannot run on this machine.
/// @param engine The engine.
/// @param bytes The module.
/// @return The loaded module.
[[nodiscard]] inline isoline::api::Module loadOrSkip(isoline::api::Engine& engine,
                                                     std::span<std::byte const> bytes)
{
    return requireOrSkip(engine.load(bytes));
}

/// The runtime module; skips the test where @p kind cannot run on this machine.
/// @param kind The kind of engine.
/// @return The loaded module, which engines made with configFor() can use.
[[nodiscard]] inline isoline::api::Module runtimeOrSkip(isoline::api::ExecutionEngine kind)
{
    return requireOrSkip(sharedRuntime(kind).module);
}

/// Defines the host functions that the runtime module imports but a test does not expect to be called: a call
/// fails.
/// @param imports Where to define them, before the test defines its own.
/// @param expected The names of those that the test defines itself.
inline void defineUnexpected(isoline::api::Imports& imports, std::initializer_list<std::string_view> expected)
{
    namespace api = isoline::api;
    for (auto const& function: hostFunctions())
        if (!std::ranges::contains(expected, function.name))
            imports.define(
                "host",
                function.name,
                function.type,
                api::makeHostFunction(
                    [](api::HostContext& /*context*/,
                       std::span<api::Value const> /*args*/,
                       std::span<api::Value> /*results*/) noexcept -> std::expected<void, api::Abrupt> {
                        return std::unexpected { api::Abrupt {
                            api::HostFailure { .kind = api::HostFailureKind::Embedder } } };
                    }));
}

} // namespace endo::runtime::testing
