// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file EmbeddedLibrary.hpp
/// The modules of the library as the build of endo has compiled them.

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>

#include <program/Library.hpp>
#include <typedtree/Tree.hpp>

namespace endo::program
{

/// Bytes in a generated source, which has them as numbers.
struct EmbeddedBytes
{
    std::span<std::uint64_t const> numbers; ///< The bytes, and zeros behind them.
    std::size_t size = 0;                   ///< How many bytes there are.

    /// @return The bytes.
    [[nodiscard]] std::span<std::byte const> bytes() const noexcept
    {
        return std::as_bytes(numbers).first(size);
    }
};

/// A module of the library in a generated source. See codegen::CompiledModule, which has the same members;
/// the places of instructions and the names of locals are left out, since nothing that runs a module needs
/// them.
struct EmbeddedModule
{
    std::string_view name;                     ///< Its name, such as `library/Prelude`.
    std::string_view file;                     ///< The name of its file.
    std::span<std::string_view const> imports; ///< The modules that it imports.
    std::span<typedtree::Mark const> marks;    ///< By number, for failure messages.
    EmbeddedBytes module;                      ///< The WebAssembly module.
    EmbeddedBytes object; ///< Its machine code, see runtime::loadEmbedded(); empty if there is none.
};

/// @param memory Where the modules keep their values.
/// @return What endo-precompile-library has made of the library; nothing if endo was cross-compiled. Valid
/// for
///         as long as the process runs.
[[nodiscard]] std::span<EmbeddedModule const> embeddedModules(codegen::ValueMemory memory) noexcept;

/// The library that is part of endo. A module that is missing there is compiled by LibraryCompiler.
class EmbeddedLibrary final: public LibraryModules
{
  public:
    /// @param modules The modules; must live as long as the process.
    /// @param memory Where they keep their values.
    EmbeddedLibrary(std::span<EmbeddedModule const> modules, codegen::ValueMemory memory);

    /// @return The one that all programs of this process share.
    [[nodiscard]] static EmbeddedLibrary& instance();

    /// @return The same with counted values.
    [[nodiscard]] static EmbeddedLibrary& counted();

    [[nodiscard]] std::expected<LibraryModule, std::string> find(std::string_view name) override;

    [[nodiscard]] codegen::ValueMemory memory() const noexcept override { return _memory; }

  private:
    codegen::ValueMemory _memory;                                    ///< See memory().
    std::map<std::string_view, LibraryModule, std::less<>> _modules; ///< By name. Never changes.
};

} // namespace endo::program
