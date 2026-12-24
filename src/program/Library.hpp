// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file Library.hpp
/// The built-in functions that are written in Endo, as compiled modules.

#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <runtime/SharedModule.hpp>

namespace endo::program
{

/// A module of the library, shared by all programs that use it.
using LibraryModule = std::shared_ptr<runtime::SharedModule const>;

/// Where the modules of the library come from. Several threads may ask at the same time.
class LibraryModules
{
  public:
    LibraryModules() = default;
    LibraryModules(LibraryModules const&) = delete;
    LibraryModules(LibraryModules&&) = delete;
    LibraryModules& operator=(LibraryModules const&) = delete;
    LibraryModules& operator=(LibraryModules&&) = delete;
    virtual ~LibraryModules() = default;

    /// @param name The name of a module, see codegen::libraryModuleOf().
    /// @return The module, or why there is none. That is a defect of endo.
    [[nodiscard]] virtual std::expected<LibraryModule, std::string> find(std::string_view name) = 0;
};

/// @param library Has the modules.
/// @return All modules of the library, each behind those it uses itself; or why one is missing, which is a
/// defect
///         of endo.
[[nodiscard]] std::expected<std::vector<LibraryModule>, std::string> wholeLibrary(LibraryModules& library);

/// Compiles a module of the library when it is asked for the first time, and keeps it.
class LibraryCompiler final: public LibraryModules
{
  public:
    /// @return The one that all programs of this process share.
    [[nodiscard]] static LibraryCompiler& instance();

    [[nodiscard]] std::expected<LibraryModule, std::string> find(std::string_view name) override;

  private:
    std::mutex _mutex; ///< Guards the modules.
    std::map<std::string, std::expected<LibraryModule, std::string>, std::less<>> _modules; ///< By name.
};

} // namespace endo::program
