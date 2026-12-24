// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <runtime/EmbeddedCode.hpp>

namespace endo::runtime
{

/// The runtime module, loaded for everything in this process that runs it with one kind of engine. To compile
/// it takes longer than anything else that a session does at its start, so the machine code in endo is used
/// if it fits this machine.
struct SharedRuntime
{
    /// Loads the module.
    /// @param kind The kind of engine.
    explicit SharedRuntime(isoline::api::ExecutionEngine kind);

    CodeOrigin code = CodeOrigin::MadeNow; ///< Where the machine code comes from.
    isoline::api::Engine
        engine; ///< What loaded it: a store of any engine with this configuration can use it.
    /// The module, which never changes; or why it cannot be loaded.
    std::expected<isoline::api::Module, isoline::api::LoadError> module;
};

/// Finds the runtime module, which the first caller loads. Any thread may call this.
/// @param kind The kind of engine.
/// @return The module, valid until the process ends.
[[nodiscard]] SharedRuntime const& sharedRuntime(isoline::api::ExecutionEngine kind);

} // namespace endo::runtime
