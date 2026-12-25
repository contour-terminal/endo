// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <iterator>
#include <ranges>
#include <utility>
#include <vector>

#include <codegen/RuntimeTypes.hpp>
#include <isoline/Features.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/NameSection.hpp>
#include <isoline/binary/TypeCanon.hpp>
#include <isoline/binary/Types.hpp>

namespace endo::codegen
{

RuntimeTypes::RuntimeTypes(std::string_view name,
                           wasm::Module module,
                           std::map<std::string, uint32_t, std::less<>> types):
    _name { name }, _module { std::move(module) }, _types { std::move(types) }
{
}

std::expected<RuntimeTypes, std::string> RuntimeTypes::read(std::span<std::byte const> bytes,
                                                            std::string_view name)
{
    auto const describe = [](std::string_view what) {
        return [what](wasm::DecodeError const& error) {
            return std::format("{}: {} at offset {}", what, wasm::specMessage(error.code), error.offset);
        };
    };
    // That for buffers has a shared memory.
    auto module = wasm::decodeModule(bytes, isoline::FeatureSet::wasm3().with(isoline::Feature::Threads))
                      .transform_error(describe("cannot read the runtime module"));
    if (!module)
        return std::unexpected { std::move(module).error() };
    auto const section =
        std::ranges::find(module->customs, wasm::NameSectionName, &wasm::CustomSection::name);
    if (section == module->customs.end())
        return std::unexpected { std::string { "the runtime module has no name section" } };
    auto names = wasm::decodeNameSection(section->bytes)
                     .transform_error(describe("cannot read the name section of the runtime module"));
    if (!names)
        return std::unexpected { std::move(names).error() };

    auto types = std::map<std::string, uint32_t, std::less<>> {};
    for (auto& [index, typeName]: names->direct.at(std::to_underlying(wasm::NameKind::Type)))
        types.emplace(std::move(typeName), index);
    return RuntimeTypes { name, *std::move(module), std::move(types) };
}

TypeRef RuntimeTypes::type(ModuleBuilder& module, std::string_view name) const
{
    auto const found = _types.find(name);
    if (found == _types.end())
        throw BuilderMisuse { std::format("the runtime module has no type {}", name) };
    auto declared = Declared {};
    return declare(module, found->second, declared);
}

FunctionRef RuntimeTypes::function(ModuleBuilder& module, std::string_view name) const
{
    auto const index = exported(wasm::ExternKind::Func, name);
    auto const* const import = importAt(wasm::ExternKind::Func, index);
    auto const type = import != nullptr
                          ? import->typeIndex
                          : _module.functions.at(index - _module.importedCount(wasm::ExternKind::Func));
    auto declared = Declared {};
    return module.importFunction(_name, name, declare(module, type, declared));
}

GlobalRef RuntimeTypes::global(ModuleBuilder& module, std::string_view name) const
{
    auto const index = exported(wasm::ExternKind::Global, name);
    auto const* const import = importAt(wasm::ExternKind::Global, index);
    auto type = import != nullptr
                    ? import->global
                    : _module.globals.at(index - _module.importedCount(wasm::ExternKind::Global)).type;
    auto declared = Declared {};
    type.type = wasm::mapTypeIndex(
        type.type, [&](uint32_t named) { return std::to_underlying(declare(module, named, declared)); });
    return module.importGlobal(_name, name, type);
}

TagRef RuntimeTypes::tag(ModuleBuilder& module, std::string_view name) const
{
    auto const index = exported(wasm::ExternKind::Tag, name);
    auto const* const import = importAt(wasm::ExternKind::Tag, index);
    auto const type = import != nullptr
                          ? import->typeIndex
                          : _module.tags.at(index - _module.importedCount(wasm::ExternKind::Tag)).typeIndex;
    auto declared = Declared {};
    return module.importTag(_name, name, declare(module, type, declared));
}

TypeRef RuntimeTypes::declare(ModuleBuilder& module, uint32_t index, Declared& declared) const
{
    if (auto const known = declared.find(index); known != declared.end())
        return known->second;
    // The last group that starts at or before the type. An empty one before it starts there too.
    auto const next = std::ranges::upper_bound(
        _module.recursionGroups, index, std::ranges::less {}, &wasm::RecursionGroup::first);
    auto const& group = *std::ranges::prev(next);
    auto const types = module.internGroup(wasm::groupForm(_module.types, group, [&](uint32_t earlier) {
        return std::to_underlying(declare(module, earlier, declared));
    }));
    for (auto const position: std::views::iota(uint32_t { 0 }, group.count))
        declared.emplace(group.first + position, types.at(position));
    return declared.at(index);
}

uint32_t RuntimeTypes::exported(wasm::ExternKind kind, std::string_view name) const
{
    auto const found = std::ranges::find(_module.exports, name, &wasm::Export::name);
    if (found == _module.exports.end() || found->kind != kind)
        throw BuilderMisuse { std::format("the runtime module does not export {} as what is asked for",
                                          name) };
    return found->index;
}

wasm::Import const* RuntimeTypes::importAt(wasm::ExternKind kind, uint32_t index) const
{
    auto ofKind = _module.imports
                  | std::views::filter([kind](wasm::Import const& import) { return import.kind == kind; })
                  | std::views::drop(index);
    return ofKind.empty() ? nullptr : &ofKind.front();
}

} // namespace endo::codegen
