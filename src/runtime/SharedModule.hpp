// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <expected>
#include <memory>
#include <span>

#include <codegen/CompiledModule.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <runtime/EmbeddedCode.hpp>

namespace endo::runtime
{

/// A compiled module that several sessions of this process use. To load it, which makes machine code of it,
/// takes much longer than to run it, so that is done only once for each kind of engine, when the first
/// session needs it. Any thread may use it.
class SharedModule
{
  public:
    /// @param module The module.
    /// @param object Its machine code from the build of endo, see loadEmbedded(); must live as long as the
    ///               process. If it is empty or does not fit, the module is compiled.
    explicit SharedModule(codegen::CompiledModule module, std::span<std::byte const> object = {});

    SharedModule(SharedModule const&) = delete;
    SharedModule(SharedModule&&) = delete;
    SharedModule& operator=(SharedModule const&) = delete;
    SharedModule& operator=(SharedModule&&) = delete;
    ~SharedModule();

    /// @return The module.
    [[nodiscard]] codegen::CompiledModule const& compiled() const noexcept { return _compiled; }

    /// @param kind The kind of engine that runs it.
    /// @param debugCode Whether a debugger can stop it there, see configFor().
    /// @return It, for any store of an engine with the configuration that configFor() gives for both; or why
    ///         it cannot be loaded.
    [[nodiscard]] std::expected<isoline::api::Module, isoline::api::LoadError> const& loaded(
        isoline::api::ExecutionEngine kind,
        isoline::api::DebugCode debugCode = isoline::api::DebugCode::Omitted) const;

    /// @param kind The kind of engine that runs it.
    /// @return Where its machine code comes from. Loads the module if nobody has done so before.
    [[nodiscard]] CodeOrigin origin(isoline::api::ExecutionEngine kind) const;

  private:
    struct Loaded;

    /// @return The module as this kind of engine has loaded it.
    [[nodiscard]] Loaded const& loadedFor(isoline::api::ExecutionEngine kind,
                                          isoline::api::DebugCode debugCode) const;

    codegen::CompiledModule _compiled;
    std::span<std::byte const> _object;   ///< Its machine code; may be empty.
    std::unique_ptr<Loaded> _native;      ///< For compiled code.
    std::unique_ptr<Loaded> _interpreted; ///< For the interpreter.
    std::unique_ptr<Loaded> _debugged;    ///< For the interpreter with a debugger.
};

} // namespace endo::runtime
