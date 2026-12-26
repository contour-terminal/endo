// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

#include <codegen/CompiledModule.hpp>
#include <program/EmbeddedLibrary.hpp>
#include <runtime/SharedModule.hpp>

namespace endo::program
{

EmbeddedLibrary::EmbeddedLibrary(std::span<EmbeddedModule const> modules, codegen::ValueMemory memory):
    _memory { memory }
{
    for (auto const& each: modules)
    {
        auto const bytes = each.module.bytes();
        auto module = codegen::CompiledModule {
            .name = std::string { each.name },
            .file = std::string { each.file },
            .imports = {},
            .bytes = { bytes.begin(), bytes.end() },
            .positions = {},
            .localNames = {},
            .marks = { each.marks.begin(), each.marks.end() },
            .commands = {},
            .tables = {},
            .session = std::nullopt,
        };
        std::ranges::transform(each.imports, std::back_inserter(module.imports), [](std::string_view name) {
            return std::string { name };
        });
        _modules.emplace(
            each.name, std::make_shared<runtime::SharedModule const>(std::move(module), each.object.bytes()));
    }
}

EmbeddedLibrary& EmbeddedLibrary::instance()
{
    static auto library =
        EmbeddedLibrary { embeddedModules(codegen::ValueMemory::Collected), codegen::ValueMemory::Collected };
    return library;
}

EmbeddedLibrary& EmbeddedLibrary::counted()
{
    static auto library =
        EmbeddedLibrary { embeddedModules(codegen::ValueMemory::Counted), codegen::ValueMemory::Counted };
    return library;
}

std::expected<LibraryModule, std::string> EmbeddedLibrary::find(std::string_view name)
{
    auto const known = _modules.find(name);
    if (known != _modules.end())
        return known->second;
    auto& compiler =
        _memory == codegen::ValueMemory::Counted ? LibraryCompiler::counted() : LibraryCompiler::instance();
    return compiler.find(name);
}

} // namespace endo::program
