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
    CodeOrigin origin = CodeOrigin::MadeNow;                          ///< Where its machine code is from.
};

SharedModule::SharedModule(codegen::CompiledModule module, std::span<std::byte const> object):
    _compiled { std::move(module) },
    _object { object },
    _native { std::make_unique<Loaded>() },
    _interpreted { std::make_unique<Loaded>() },
    _debugged { std::make_unique<Loaded>() }
{
}

SharedModule::~SharedModule() = default;

SharedModule::Loaded const& SharedModule::loadedFor(api::ExecutionEngine kind, api::DebugCode debugCode) const
{
    auto const& place = kind == api::ExecutionEngine::Compiled ? _native
                        : debugCode == api::DebugCode::Emitted ? _debugged
                                                               : _interpreted;
    auto& loaded = *place;
    std::call_once(loaded.once, [&] {
        auto const& engine = sharedRuntime(kind, debugCode).engine;
        if (kind == api::ExecutionEngine::Compiled)
        {
            if (auto embedded = loadEmbedded(engine, _object))
            {
                loaded.module.emplace(*std::move(embedded));
                loaded.origin = CodeOrigin::Embedded;
                return;
            }
        }
        loaded.module.emplace(engine.load(_compiled.bytes));
    });
    return loaded;
}

std::expected<api::Module, api::LoadError> const& SharedModule::loaded(api::ExecutionEngine kind,
                                                                       api::DebugCode debugCode) const
{
    return loadedFor(kind, debugCode).module.value();
}

CodeOrigin SharedModule::origin(api::ExecutionEngine kind) const
{
    return loadedFor(kind, api::DebugCode::Omitted).origin;
}

} // namespace endo::runtime
