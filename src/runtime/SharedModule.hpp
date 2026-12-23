// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <memory>

#include <codegen/CompiledModule.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>

namespace endo::runtime
{

/// A compiled module that several sessions of this process use. To load it, which makes machine code of it,
/// takes much longer than to run it, so that is done only once for each kind of engine, when the first
/// session needs it. Any thread may use it.
class SharedModule
{
  public:
    /// @param module The module.
    explicit SharedModule(codegen::CompiledModule module);

    SharedModule(SharedModule const&) = delete;
    SharedModule(SharedModule&&) = delete;
    SharedModule& operator=(SharedModule const&) = delete;
    SharedModule& operator=(SharedModule&&) = delete;
    ~SharedModule();

    /// @return The module.
    [[nodiscard]] codegen::CompiledModule const& compiled() const noexcept { return _compiled; }

    /// @param kind The kind of engine that runs it.
    /// @return It, for any store of an engine with the configuration that configFor() gives for that kind; or
    ///         why it cannot be loaded.
    [[nodiscard]] std::expected<isoline::api::Module, isoline::api::LoadError> const& loaded(
        isoline::api::ExecutionEngine kind) const;

  private:
    struct Loaded;

    codegen::CompiledModule _compiled;
    std::unique_ptr<Loaded> _native;      ///< For compiled code.
    std::unique_ptr<Loaded> _interpreted; ///< For the interpreter.
};

} // namespace endo::runtime
