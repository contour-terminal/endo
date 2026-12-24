// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <ranges>
#include <utility>

#include <debugger/DebuggedModules.hpp>
#include <isoline/binary/NameSection.hpp>

namespace endo::debugger
{

namespace api = isoline::api;
namespace debug = isoline::debug;
namespace wasm = isoline::binary;

namespace
{
    /// The names of the functions of a module, by index.
    std::map<uint32_t, std::string> functionNames(debug::CodeMap const& map)
    {
        auto names = std::map<uint32_t, std::string> {};
        auto const sections = map.customSections();
        auto const section = std::ranges::find(sections, wasm::NameSectionName, &api::CustomSection::name);
        if (section == sections.end())
            return names;
        if (auto const known = wasm::decodeNameSection(section->bytes))
            for (auto const& [index, name]: known->direct.at(std::to_underlying(wasm::NameKind::Function)))
                names.emplace(index, name);
        return names;
    }
} // namespace

std::expected<DebuggedModules, std::string> DebuggedModules::load(
    std::span<std::shared_ptr<runtime::SharedModule const> const> modules)
{
    auto result = DebuggedModules {};
    for (auto const& shared: modules)
    {
        auto const& compiled = shared->compiled();
        auto const& loaded = shared->loaded(api::ExecutionEngine::Interpreter, api::DebugCode::Emitted);
        if (!loaded)
            return std::unexpected { std::format("{}: {}", compiled.file, api::describe(loaded.error())) };
        auto const map = debug::CodeMap::of(*loaded);
        auto functions = map ? functionNames(*map) : std::map<uint32_t, std::string> {};
        // What checks the condition of a type is a function that nobody has written.
        auto positions = compiled.positions;
        std::erase_if(positions, [&](codegen::SourcePosition const& each) {
            auto const name = functions.find(each.function);
            return name != functions.end() && typedtree::isConditionName(name->second);
        });
        auto lines = SourceLines::of(*loaded, positions);
        if (!lines)
            return std::unexpected { std::format("{}: {}", compiled.file, lines.error()) };
        result._sources.push_back({ .shared = shared,
                                    .module = *loaded,
                                    .file = compiled.file,
                                    .lines = *std::move(lines),
                                    .functions = std::move(functions) });
    }
    return result;
}

SourceModule const* DebuggedModules::sourceOf(debug::PausedGuest const& guest,
                                              debug::FrameInfo const& frame) const
{
    auto const* const module = guest.moduleOf(frame);
    if (module == nullptr)
        return nullptr;
    auto const found = std::ranges::find_if(
        _sources, [&](SourceModule const& source) { return &source.module.code() == &module->code(); });
    return found != _sources.end() && found->lines.hasLines(frame.location.function) ? &*found : nullptr;
}

std::vector<debug::OffsetRange> DebuggedModules::passedBy(debug::PausedGuest const& guest,
                                                          debug::FrameInfo const& frame)
{
    if (auto const* const source = sourceOf(guest, frame))
        return source->lines.betweenLines(frame.location.function);
    auto const* const module = guest.moduleOf(frame);
    if (module == nullptr)
        return {};
    auto known = _maps.find(&module->code());
    if (known == _maps.end())
    {
        auto map = debug::CodeMap::of(*module);
        if (!map)
            return {};
        known = _maps.emplace(&module->code(), *std::move(map)).first;
    }
    auto const& map = known->second;
    auto const function = frame.location.function;
    auto const first = map.locationOf(function, 0);
    auto const last = map.instructionCount(function).and_then(
        [&](uint32_t count) { return map.locationOf(function, count - 1); });
    if (!first || !last)
        return {};
    return { { .begin = first->offset, .end = last->offset + 1 } };
}

} // namespace endo::debugger
