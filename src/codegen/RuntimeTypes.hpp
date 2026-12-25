// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>

#include <codegen/FunctionBuilder.hpp>
#include <codegen/ModuleBuilder.hpp>
#include <isoline/binary/Module.hpp>

namespace endo::codegen
{

/// The types and signatures of the runtime module, read from the module itself, so that they are written down
/// only once.
///
/// It brings them into a module under construction by name. The same name gives the same reference in the
/// same module, but every call looks it up anew: keep what is needed often. A name the runtime module does
/// not have throws BuilderMisuse.
class RuntimeTypes
{
  public:
    /// The name under which generated modules import the runtime module.
    static constexpr auto ModuleName = std::string_view { "runtime" };

    /// The name under which they import the module for threads and locks (runtime::threadsModule()).
    static constexpr auto ThreadsName = std::string_view { "threads" };

    /// The same for the module for buffers (runtime::buffersModule()).
    static constexpr auto BuffersName = std::string_view { "buffers" };

    /// Reads the runtime module.
    /// @param bytes The module (runtime::runtimeModule()). It has to have a name section, as types are found
    ///              by the names they have there.
    /// @param name The name under which generated modules import it.
    /// @return Its types; or a message saying why they cannot be read.
    [[nodiscard]] static std::expected<RuntimeTypes, std::string> read(std::span<std::byte const> bytes,
                                                                       std::string_view name = ModuleName);

    /// Declares a type in @p module, with its recursion group and everything that names.
    /// @param module The module under construction.
    /// @param name The type's name in runtime.wat, without `$`.
    /// @return The type.
    [[nodiscard]] TypeRef type(ModuleBuilder& module, std::string_view name) const;

    /// Imports a function into @p module, with its type.
    /// @param module The module under construction.
    /// @param name What the runtime module exports it as.
    /// @return The function.
    [[nodiscard]] FunctionRef function(ModuleBuilder& module, std::string_view name) const;

    /// Imports a global into @p module, with its type.
    /// @param module The module under construction.
    /// @param name What the runtime module exports it as.
    /// @return The global.
    [[nodiscard]] GlobalRef global(ModuleBuilder& module, std::string_view name) const;

    /// Imports an exception tag into @p module, with its type.
    /// @param module The module under construction.
    /// @param name What the runtime module exports it as.
    /// @return The tag.
    [[nodiscard]] TagRef tag(ModuleBuilder& module, std::string_view name) const;

  private:
    /// The types declared so far for one request, by their index in the runtime module.
    using Declared = std::map<uint32_t, TypeRef>;

    /// Takes the decoded module and the indices of its types by name.
    RuntimeTypes(std::string_view name,
                 wasm::Module module,
                 std::map<std::string, uint32_t, std::less<>> types);

    /// Declares the type with the index @p index in @p module.
    [[nodiscard]] TypeRef declare(ModuleBuilder& module, uint32_t index, Declared& declared) const;
    /// The index of an export, after checking that it exists.
    [[nodiscard]] uint32_t exported(wasm::ExternKind kind, std::string_view name) const;
    /// The import behind the index @p index of @p kind; null if the runtime module defines it itself.
    [[nodiscard]] wasm::Import const* importAt(wasm::ExternKind kind, uint32_t index) const;

    std::string _name;                                   ///< See read().
    wasm::Module _module;                                ///< The runtime module.
    std::map<std::string, uint32_t, std::less<>> _types; ///< The indices of its types, by name.
};

} // namespace endo::codegen
