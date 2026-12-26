// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>

#include <codegen/ModuleBuilder.hpp>
#include <isoline/binary/NameSection.hpp>
#include <isoline/binary/Opcode.hpp>

namespace endo::codegen
{

// ---- Index spaces

uint32_t ModuleBuilder::IndexSpace::add(Origin origin)
{
    auto& count = origin == Origin::Imported ? _importedCount : _definedCount;
    _entries.push_back(Entry { .origin = origin, .position = count });
    ++count;
    return static_cast<uint32_t>(_entries.size() - 1);
}

uint32_t ModuleBuilder::IndexSpace::indexOf(uint32_t number) const
{
    if (number >= _entries.size())
        throw BuilderMisuse { "a module was given a reference of another module" };
    auto const& entry = _entries[number];
    return entry.origin == Origin::Imported ? entry.position : _importedCount + entry.position;
}

ModuleBuilder::ModuleBuilder(std::string_view name): _name { name }
{
    detail::requireUtf8(name);
}

// ---- Types

TypeRef ModuleBuilder::internType(wasm::SubType const& type)
{
    return internGroup(std::span { &type, 1 }).front();
}

TypeRef ModuleBuilder::internType(wasm::FuncType const& type)
{
    return internType(wasm::SubType { .composite = type });
}

std::vector<TypeRef> ModuleBuilder::internGroup(std::span<wasm::SubType const> group)
{
    requireOpen();
    // Members refer to each other by position and to other types by index. Every other type has only one
    // index, so equal groups look the same.
    auto const [entry, isNew] = _groups.try_emplace(std::vector(group.begin(), group.end()),
                                                    static_cast<uint32_t>(_module.types.size()));
    auto const first = entry->second;
    if (isNew)
    {
        auto const count = static_cast<uint32_t>(group.size());
        auto const requireDeclared = [&](uint32_t index) {
            if (index >= first
                && (index < std::to_underlying(groupMember(0))
                    || index >= std::to_underlying(groupMember(count))))
                throw BuilderMisuse {
                    "a type refers to one that is declared neither before it nor in its group"
                };
        };
        for (auto const& type: group)
            wasm::forEachTypeIndex(type, requireDeclared);
        _module.types.append_range(wasm::resolveGroupForm(group, first));
        _module.recursionGroups.push_back(wasm::RecursionGroup { .first = first, .count = count });
    }
    return std::views::iota(first, first + static_cast<uint32_t>(group.size()))
           | std::views::transform([](uint32_t index) { return TypeRef { index }; })
           | std::ranges::to<std::vector>();
}

wasm::FuncType const& ModuleBuilder::signatureOf(TypeRef type) const
{
    auto const index = std::to_underlying(type);
    auto const* const signature =
        index < _module.types.size() ? wasm::asFuncType(_module.types[index]) : nullptr;
    if (signature == nullptr)
        throw BuilderMisuse { std::format("type {} is no function type", index) };
    return *signature;
}

// ---- Imports

FunctionRef ModuleBuilder::importFunction(std::string_view module, std::string_view name, TypeRef type)
{
    static_cast<void>(signatureOf(type));
    return FunctionRef { import(_functionSpace,
                                ImportKey { .module = std::string { module },
                                            .name = std::string { name },
                                            .kind = wasm::ExternKind::Func,
                                            .typeIndex = std::to_underlying(type),
                                            .value = {},
                                            .mutability = {} }) };
}

GlobalRef ModuleBuilder::importGlobal(std::string_view module,
                                      std::string_view name,
                                      wasm::GlobalType const& type)
{
    return GlobalRef { import(_globalSpace,
                              ImportKey { .module = std::string { module },
                                          .name = std::string { name },
                                          .kind = wasm::ExternKind::Global,
                                          .typeIndex = 0,
                                          .value = type.type,
                                          .mutability = type.mutability }) };
}

void ModuleBuilder::importTable(std::string_view module, std::string_view name)
{
    requireOpen();
    if (std::ranges::contains(_module.imports, wasm::ExternKind::Table, &wasm::Import::kind))
        return;
    auto entry = wasm::Import {};
    entry.moduleIndex = importModuleIndex(module);
    entry.name = name;
    entry.kind = wasm::ExternKind::Table;
    entry.table = { .element = wasm::FuncRef, .limits = {} };
    _module.imports.push_back(std::move(entry));
}

void ModuleBuilder::importMemory(std::string_view module, std::string_view name, wasm::MemoryType const& type)
{
    requireOpen();
    if (std::ranges::contains(_module.imports, wasm::ExternKind::Memory, &wasm::Import::kind))
        return;
    auto entry = wasm::Import {};
    entry.moduleIndex = importModuleIndex(module);
    entry.name = name;
    entry.kind = wasm::ExternKind::Memory;
    entry.memory = type;
    _module.imports.push_back(std::move(entry));
}

TagRef ModuleBuilder::importTag(std::string_view module, std::string_view name, TypeRef type)
{
    static_cast<void>(signatureOf(type));
    return TagRef { import(_tagSpace,
                           ImportKey { .module = std::string { module },
                                       .name = std::string { name },
                                       .kind = wasm::ExternKind::Tag,
                                       .typeIndex = std::to_underlying(type),
                                       .value = {},
                                       .mutability = {} }) };
}

uint32_t ModuleBuilder::import(IndexSpace& space, ImportKey key)
{
    requireOpen();
    detail::requireUtf8(key.module);
    detail::requireUtf8(key.name);
    if (auto const known = _imports.find(key); known != _imports.end())
        return known->second;

    auto entry = wasm::Import {};
    entry.moduleIndex = importModuleIndex(key.module);
    entry.name = key.name;
    entry.kind = key.kind;
    entry.typeIndex = key.typeIndex;
    entry.global = { .type = key.value, .mutability = key.mutability };
    _module.imports.push_back(std::move(entry));

    auto const number = space.add(Origin::Imported);
    _imports.emplace(std::move(key), number);
    return number;
}

uint32_t ModuleBuilder::importModuleIndex(std::string_view name)
{
    auto& names = _module.importModules;
    auto const found = std::ranges::find(names, name);
    auto const index = static_cast<uint32_t>(std::ranges::distance(names.begin(), found));
    if (found == names.end())
        names.emplace_back(name);
    return index;
}

// ---- Definitions

FunctionBuilder& ModuleBuilder::addFunction(TypeRef type, std::string_view name)
{
    requireOpen();
    auto const& signature = signatureOf(type);
    auto const self = FunctionRef { _functionSpace.add(Origin::Defined) };
    return _functions.emplace_back(self, type, signature, name, _check);
}

void ModuleBuilder::checkEverywhere(EndCheck check)
{
    requireOpen();
    if (!_functions.empty())
        throw BuilderMisuse { "checks were asked for after the first function" };
    _check = check;
}

GlobalRef ModuleBuilder::addGlobal(wasm::GlobalType const& type, ExpressionBuilder& expression)
{
    _module.globals.push_back(wasm::Global { .type = type, .init = expression.takeInstructions() });
    return GlobalRef { _globalSpace.add(Origin::Defined) };
}

TagRef ModuleBuilder::addTag(TypeRef type)
{
    requireOpen();
    static_cast<void>(signatureOf(type));
    _module.tags.push_back(wasm::Tag { .typeIndex = std::to_underlying(type) });
    return TagRef { _tagSpace.add(Origin::Defined) };
}

DataRef ModuleBuilder::addData(std::span<std::byte const> bytes)
{
    requireOpen();
    auto segment = wasm::DataSegment {};
    segment.bytes.assign(bytes.begin(), bytes.end());
    _module.data.push_back(std::move(segment));
    return DataRef { static_cast<uint32_t>(_module.data.size() - 1) };
}

// ---- Exports

void ModuleBuilder::exportAs(std::string_view name, FunctionRef function)
{
    addExport(name, wasm::ExternKind::Func, std::to_underlying(function));
}

void ModuleBuilder::exportAs(std::string_view name, GlobalRef global)
{
    addExport(name, wasm::ExternKind::Global, std::to_underlying(global));
}

void ModuleBuilder::exportAs(std::string_view name, TagRef tag)
{
    addExport(name, wasm::ExternKind::Tag, std::to_underlying(tag));
}

void ModuleBuilder::addExport(std::string_view name, wasm::ExternKind kind, uint32_t number)
{
    requireOpen();
    detail::requireUtf8(name);
    if (!_exportNames.emplace(name).second)
        throw BuilderMisuse { std::format("a module exports {} twice", name) };
    _module.exports.push_back(wasm::Export { .name = std::string { name }, .kind = kind, .index = number });
}

// ---- The result

void ModuleBuilder::requireOpen() const
{
    if (_stage == Stage::Finished)
        throw BuilderMisuse { "a module was changed after finish()" };
}

wasm::Module ModuleBuilder::finish()
{
    requireOpen();
    std::ranges::for_each(_functions, &FunctionBuilder::requireComplete);
    _stage = Stage::Finished;

    for (auto& function: _functions)
    {
        auto code = function.finish();
        resolve(code.body);
        for (auto& clause: code.catchClauses)
            if (wasm::catchesByTag(clause.kind))
                clause.tag = _tagSpace.indexOf(clause.tag);
        _module.functions.push_back(code.typeIndex);
        _module.code.push_back(std::move(code));
    }
    for (auto& global: _module.globals)
        resolve(global.init);
    for (auto& exported: _module.exports)
        exported.index = spaceOf(exported.kind).indexOf(exported.index);
    declareReferencedFunctions();
    if (wasm::codeNamesDataSegment(_module))
        _module.dataCount = static_cast<uint32_t>(_module.data.size());
    addNameSection();
    return std::move(_module);
}

uint32_t ModuleBuilder::indexOf(FunctionRef function) const
{
    if (_stage == Stage::Open)
        throw BuilderMisuse { "the index of a function is known only after finish()" };
    return _functionSpace.indexOf(std::to_underlying(function));
}

uint32_t ModuleBuilder::indexOf(GlobalRef global) const
{
    if (_stage == Stage::Open)
        throw BuilderMisuse { "the index of a global is known only after finish()" };
    return _globalSpace.indexOf(std::to_underlying(global));
}

ModuleBuilder::IndexSpace const& ModuleBuilder::spaceOf(wasm::ExternKind kind) const
{
    switch (kind)
    {
        case wasm::ExternKind::Func: return _functionSpace;
        case wasm::ExternKind::Global: return _globalSpace;
        case wasm::ExternKind::Tag: return _tagSpace;
        case wasm::ExternKind::Table:
        case wasm::ExternKind::Memory: break;
    }
    throw BuilderMisuse { "a module has only functions, globals and tags" };
}

ModuleBuilder::IndexSpace const* ModuleBuilder::spaceNamedBy(wasm::ImmediateKind immediate) const noexcept
{
    switch (immediate)
    {
        case wasm::ImmediateKind::FunctionIndex: return &_functionSpace;
        case wasm::ImmediateKind::GlobalIndex: return &_globalSpace;
        case wasm::ImmediateKind::TagIndex: return &_tagSpace;
        default: return nullptr;
    }
}

void ModuleBuilder::resolve(std::span<wasm::Instruction> instructions) const
{
    for (auto& instruction: instructions)
    {
        auto const immediate = wasm::opcodeInfo(instruction.opcode).immediate;
        if (auto const* const space = spaceNamedBy(immediate))
            instruction.a = space->indexOf(instruction.a);
        if (immediate == wasm::ImmediateKind::TypeData && instruction.b >= _module.data.size())
            throw BuilderMisuse { "a module was given a data segment of another module" };
    }
}

void ModuleBuilder::declareReferencedFunctions()
{
    auto referenced = std::set<uint32_t> {};
    for (auto const& function: _module.code)
        for (auto const& instruction: function.body)
            if (instruction.opcode == wasm::Opcode::RefFunc)
                referenced.insert(instruction.a);
    if (referenced.empty())
        return;
    auto segment = wasm::ElementSegment {};
    segment.mode = wasm::SegmentMode::Declarative;
    segment.type = wasm::NonNullFuncRef;
    segment.items = std::vector<uint32_t>(referenced.begin(), referenced.end());
    _module.elements.push_back(std::move(segment));
}

void ModuleBuilder::addNameSection()
{
    auto names = wasm::NameSection {};
    if (!_name.empty())
        names.module = _name;
    auto& functionNames = names.direct.at(std::to_underlying(wasm::NameKind::Function));
    auto& localNames = names.indirect.at(std::to_underlying(wasm::NameKind::Local));
    for (auto const& function: _functions)
    {
        auto const index = indexOf(function.ref());
        if (!function.name().empty())
            functionNames.push_back(wasm::NameAssoc { .index = index, .name = function.name() });
        if (auto locals = function.localNames(); !locals.empty())
            localNames.push_back(wasm::IndirectNameMap { .index = index, .names = std::move(locals) });
    }
    if (names != wasm::NameSection {})
        _module.customs.push_back(wasm::CustomSection { .name = std::string { wasm::NameSectionName },
                                                        .bytes = wasm::encodeNameSection(names) });
}

} // namespace endo::codegen
