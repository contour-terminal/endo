// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file DebuggedModules.hpp
/// The modules of a debugged program: which has source, and where its frames stand in it.

#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <debugger/SourceLines.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <runtime/SharedModule.hpp>

namespace endo::debugger
{

/// A module that was compiled from a file of the user.
struct SourceModule
{
    std::shared_ptr<runtime::SharedModule const> shared; ///< The module; never null.
    isoline::api::Module module;                         ///< It with debug code.
    std::filesystem::path file;                          ///< Its file, absolute.
    SourceLines lines;                                   ///< Its lines.
    std::map<uint32_t, std::string> functions;           ///< The names of its functions, by index.
};

/// The modules of a program under the debugger.
class DebuggedModules
{
  public:
    /// @param modules Those with source, in the order in which they run.
    /// @return They, loaded with debug code; or why that does not work, which is a mistake of endo.
    [[nodiscard]] static std::expected<DebuggedModules, std::string> load(
        std::span<std::shared_ptr<runtime::SharedModule const> const> modules);

    /// @return The modules with source, in the order in which they run.
    [[nodiscard]] std::span<SourceModule const> sources() const noexcept { return _sources; }

    /// @param guest The paused program.
    /// @param frame One of its frames.
    /// @return Its module; null if the frame has no source: a function of endo, or one that the code
    ///         generator added.
    [[nodiscard]] SourceModule const* sourceOf(isoline::debug::PausedGuest const& guest,
                                               isoline::debug::FrameInfo const& frame) const;

    /// @param guest The paused program.
    /// @param frame One of its frames.
    /// @return What a step by a line stays within there: the code between the beginnings of lines, or all of
    /// a
    ///         function without source.
    [[nodiscard]] std::vector<isoline::debug::OffsetRange> passedBy(isoline::debug::PausedGuest const& guest,
                                                                    isoline::debug::FrameInfo const& frame);

  private:
    std::vector<SourceModule> _sources;
    /// The code of modules without source, made when a step comes there: by the module's code.
    std::map<void const*, isoline::debug::CodeMap> _maps;
};

} // namespace endo::debugger
