// SPDX-License-Identifier: Apache-2.0
#include <mutex>
#include <optional>
#include <utility>

#include <runtime/SharedModule.hpp>
#include <runtime/SharedRuntime.hpp>

namespace endo::runtime
{

namespace api = isoline::api;

/// The module as one kind of engine has loaded it.
struct SharedModule::Loaded
{
    std::once_flag once;                                              ///< Whether it was loaded.
    std::optional<std::expected<api::Module, api::LoadError>> module; ///< Set once it was.
};

SharedModule::SharedModule(codegen::CompiledModule module):
    _compiled { std::move(module) },
    _native { std::make_unique<Loaded>() },
    _interpreted { std::make_unique<Loaded>() }
{
}

SharedModule::~SharedModule() = default;

std::expected<api::Module, api::LoadError> const& SharedModule::loaded(api::ExecutionEngine kind) const
{
    auto& loaded = kind == api::ExecutionEngine::Compiled ? *_native : *_interpreted;
    std::call_once(loaded.once,
                   [&] { loaded.module.emplace(sharedRuntime(kind).engine.load(_compiled.bytes)); });
    return loaded.module.value();
}

} // namespace endo::runtime
