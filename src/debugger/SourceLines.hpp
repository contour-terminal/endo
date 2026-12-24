// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file SourceLines.hpp
/// Which code of a compiled module belongs to which line, and where a person expects a debugger to stop.

#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <codegen/CompiledModule.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <typedtree/Tree.hpp>

namespace endo::debugger
{

/// The lines of one module.
///
/// The code generator gives each instruction the range of the expression it comes from. So a line's code can
/// be in several pieces: that of a call goes on once the arguments, which can be on other lines, are done. A
/// person wants to see each line once, when it begins. Therefore a line begins, in each function, at the
/// first instruction there that does what the line says, and nowhere else. Constants and variables for a
/// call are fetched long before, so they count only for a line that has nothing else. What the code
/// generator adds of its own never counts: a function that has only that is as one without source.
class SourceLines
{
  public:
    /// Where to stop for a line.
    struct Line
    {
        uint32_t line = 0;                                ///< The line.
        std::vector<isoline::debug::CodeLocation> places; ///< Where it begins, once for each function.
    };

    /// @param module The module, loaded by an engine that makes debug code.
    /// @param positions CompiledModule::positions of it.
    /// @return Its lines; or why there are none, which is a mistake of endo.
    [[nodiscard]] static std::expected<SourceLines, std::string> of(
        isoline::api::Module const& module, std::span<codegen::SourcePosition const> positions);

    /// @param line A line.
    /// @return It, or the next one with code; nothing if none follows.
    [[nodiscard]] std::optional<Line> lineFrom(uint32_t line) const;

    /// @param where An instruction.
    /// @return Its place in the source; nothing for code that the source does not have.
    [[nodiscard]] std::optional<typedtree::SourceRange> rangeAt(
        isoline::debug::CodeLocation const& where) const;

    /// @param where An instruction.
    /// @return Whether a line begins with it.
    [[nodiscard]] bool isLineStart(isoline::debug::CodeLocation const& where) const;

    /// @param function A function of the module.
    /// @return Whether a line begins in it.
    [[nodiscard]] bool hasLines(uint32_t function) const;

    /// @param function A function of the module.
    /// @return All of its code but the instructions that lines begin with: what a step by a line passes.
    ///         Nothing for a function without lines.
    [[nodiscard]] std::vector<isoline::debug::OffsetRange> betweenLines(uint32_t function) const;

  private:
    /// An instruction that has a place in the source.
    struct Instruction
    {
        uint32_t offset = 0;          ///< Its module offset.
        typedtree::SourceRange range; ///< The place.
    };

    /// The code of a function.
    struct Function
    {
        isoline::debug::OffsetRange body;      ///< From the first instruction to behind the last one's start.
        std::vector<Instruction> instructions; ///< By offset.
        std::map<uint32_t, uint32_t> starts;   ///< Where each line begins, by offset: the line.
    };

    std::map<uint32_t, Function> _functions; ///< Those with lines, by index.
};

} // namespace endo::debugger
