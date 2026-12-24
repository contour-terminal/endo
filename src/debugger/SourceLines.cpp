// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <iterator>
#include <map>
#include <ranges>

#include <debugger/SourceLines.hpp>
#include <isoline/debug/CodeMap.hpp>

namespace endo::debugger
{

namespace debug = isoline::debug;

namespace
{
    /// Where a line begins, as far as is known.
    struct Beginning
    {
        uint32_t offset = 0;              ///< The instruction.
        codegen::InstructionRole role {}; ///< What it does.
    };
} // namespace

std::expected<SourceLines, std::string> SourceLines::of(isoline::api::Module const& module,
                                                        std::span<codegen::SourcePosition const> positions)
{
    auto const map = debug::CodeMap::of(module);
    if (!map)
        return std::unexpected { std::string { "the module was loaded without debug code" } };

    auto lines = SourceLines {};
    for (auto const &ofFunction: positions | std::views::chunk_by([](auto const& left, auto const& right) {
                                     return left.function == right.function;
                                 }))
    {
        auto const index = ofFunction.front().function;
        auto const count = map->instructionCount(index);
        auto const first = map->locationOf(index, 0);
        auto const last = count.and_then([&](uint32_t all) { return map->locationOf(index, all - 1); });
        if (!first || !last)
            return std::unexpected { std::format("the module has no code for function {}", index) };

        auto function = Function { .body = { .begin = first->offset, .end = last->offset + 1 },
                                   .instructions = {},
                                   .starts = {} };
        auto begun = std::map<uint32_t, Beginning> {}; // By line.
        for (auto const& position: ofFunction)
        {
            auto const where = map->locationOf(index, position.instruction);
            if (!where)
                return std::unexpected { std::format(
                    "function {} has no instruction {}", index, position.instruction) };
            function.instructions.push_back({ .offset = where->offset, .range = position.range });
            // Code that is never reached cannot be stopped at.
            if (position.role == codegen::InstructionRole::Added || !map->ordinalOf(*where))
                continue;
            auto const [known, isNew] = begun.try_emplace(
                position.range.line, Beginning { .offset = where->offset, .role = position.role });
            if (!isNew && position.role > known->second.role)
                known->second = { .offset = where->offset, .role = position.role };
        }
        for (auto const& [line, beginning]: begun)
            function.starts.emplace(beginning.offset, line);
        lines._functions.emplace(index, std::move(function));
    }
    return lines;
}

std::optional<SourceLines::Line> SourceLines::lineFrom(uint32_t line) const
{
    auto found = std::optional<Line> {};
    for (auto const& [index, function]: _functions)
        for (auto const& [offset, started]: function.starts)
        {
            if (started < line || (found && started > found->line))
                continue;
            if (!found || started < found->line)
                found = Line { .line = started, .places = {} };
            found->places.push_back({ .function = index, .offset = offset });
        }
    return found;
}

std::optional<typedtree::SourceRange> SourceLines::rangeAt(debug::CodeLocation const& where) const
{
    auto const function = _functions.find(where.function);
    if (function == _functions.end())
        return std::nullopt;
    auto const& instructions = function->second.instructions;
    auto const found = std::ranges::lower_bound(instructions, where.offset, {}, &Instruction::offset);
    if (found == instructions.end() || found->offset != where.offset)
        return std::nullopt;
    return found->range;
}

bool SourceLines::isLineStart(debug::CodeLocation const& where) const
{
    auto const function = _functions.find(where.function);
    return function != _functions.end() && function->second.starts.contains(where.offset);
}

bool SourceLines::hasLines(uint32_t function) const
{
    auto const found = _functions.find(function);
    return found != _functions.end() && !found->second.starts.empty();
}

std::vector<debug::OffsetRange> SourceLines::betweenLines(uint32_t function) const
{
    auto const found = _functions.find(function);
    if (found == _functions.end() || found->second.starts.empty())
        return {};
    auto ranges = std::vector<debug::OffsetRange> {};
    auto begin = found->second.body.begin;
    for (auto const start: found->second.starts | std::views::keys)
    {
        if (begin < start)
            ranges.push_back({ .begin = begin, .end = start });
        begin = start + 1;
    }
    if (begin < found->second.body.end)
        ranges.push_back({ .begin = begin, .end = found->second.body.end });
    return ranges;
}

} // namespace endo::debugger
