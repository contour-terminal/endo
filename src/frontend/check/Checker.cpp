// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <iterator>
#include <ranges>
#include <string_view>
#include <tuple>

#include <frontend/check/Checker.hpp>
#include <frontend/check/EffectRules.hpp>
#include <frontend/check/FileKind.hpp>
#include <frontend/check/ModuleCheck.hpp>
#include <frontend/syntax/Parser.hpp>

namespace endo::frontend
{

namespace
{
    /// @return Whether two lists of diagnostics are equal.
    [[nodiscard]] bool areEqual(std::vector<Diagnostic> const& left, std::vector<Diagnostic> const& right)
    {
        auto const parts = [](Diagnostic const& diagnostic) {
            return std::tie(diagnostic.severity,
                            diagnostic.message,
                            diagnostic.file,
                            diagnostic.range,
                            diagnostic.hint,
                            diagnostic.cause,
                            diagnostic.fix);
        };
        return std::ranges::equal(left, right, {}, parts, parts);
    }

    /// @return A result with nothing but the file.
    [[nodiscard]] CheckResult resultFor(std::string file, std::string module, std::string source)
    {
        return { .file = std::move(file),
                 .module = std::move(module),
                 .source = std::move(source),
                 .tree = {},
                 .diagnostics = {},
                 .waiting = {},
                 .notSupported = {},
                 .manualResources = {},
                 .faultyModules = {},
                 .effects = {},
                 .unlimitedEffects = {} };
    }
} // namespace

Checker::Checker(Catalogue const& catalogue, ModuleSource& modules, EffectChecks effects):
    _catalogue { catalogue }, _modules { modules }, _effects { effects }
{
}

Checker::~Checker()
{
    _known.clear();
    release(std::move(_interfaces));
}

void Checker::release(std::vector<Interface> interfaces)
{
    while (!interfaces.empty())
        interfaces.pop_back();
}

void Checker::forgetOldTexts(std::filesystem::path const& path, std::string_view source)
{
    auto const versions = _known.find(path);
    if (versions == _known.end())
        return;
    auto outdated = std::set<ModuleInterface const*> {};
    for (auto const& version: versions->second)
        if (version.source != source)
            outdated.insert(version.interface.get());
    if (outdated.empty())
        return;

    // Each interface is behind those that it refers to, so one pass finds all that depend on the old ones.
    auto kept = std::vector<Interface> {};
    auto released = std::vector<Interface> {};
    for (auto& known: _interfaces)
    {
        auto const* const interface = known.interface.get();
        if (std::ranges::any_of(known.needs, [&](auto const* needed) { return outdated.contains(needed); }))
            outdated.insert(interface);
        (outdated.contains(interface) ? released : kept).push_back(std::move(known));
    }
    _interfaces = std::move(kept);
    for (auto& [other, modules]: _known)
        std::erase_if(modules,
                      [&](KnownModule const& module) { return outdated.contains(module.interface.get()); });
    release(std::move(released));
}

std::vector<CheckResult> Checker::check(std::string source,
                                        std::filesystem::path const& path,
                                        std::string session)
{
    auto results = std::vector<CheckResult> {};
    auto file = examineWith(std::move(source), path, &results);
    auto result = resultFor(std::move(file.name), {}, std::move(file.source));
    result.diagnostics = std::move(file.diagnostics);
    result.faultyModules = std::move(file.faultyModules);
    auto const part = SessionPart { .session = std::move(session) };
    completeResult(result, file.typed, file.ownership, _catalogue, file.imported, &part);
    results.insert(results.begin(), std::move(result));
    return results;
}

ExaminedFile Checker::examine(std::string source, std::filesystem::path const& path)
{
    return examineWith(std::move(source), path, nullptr);
}

ExaminedFile Checker::examineWith(std::string source,
                                  std::filesystem::path const& path,
                                  std::vector<CheckResult>* results)
{
    _modules.forgetFiles();
    auto const name = pathForMessage(path);
    auto diagnostics = Diagnostics { name };
    auto file = syntax::parse(source, name, diagnostics);
    auto graph = loadImports(file, path, _modules, diagnostics);
    auto modules = std::vector<ProgramModule> {};
    for (auto& module: graph.modules)
    {
        auto checked = checkModule(module, modules, results);
        modules.push_back(std::move(checked));
    }
    auto imports = importsOf(graph.imports, modules);
    auto [typed, ownership] =
        checkFile(std::move(file),
                  source,
                  fileKindOf(path),
                  fileAccessOf(path),
                  _catalogue,
                  imports.exports,
                  diagnostics,
                  effectStepFor(path.empty() ? EffectPlace::TypedLine : EffectPlace::File, imports));
    return { .name = name,
             .source = std::move(source),
             .typed = std::move(typed),
             .ownership = std::move(ownership),
             .imported = std::move(imports.exports),
             .modules = std::move(graph),
             .diagnostics = listOf(diagnostics),
             .faultyModules = imports.faulty | std::ranges::to<std::vector>(),
             .effects = _effects };
}

Checker::Imports Checker::importsOf(ModuleImports const& names, std::vector<ProgramModule> const& modules)
{
    auto imports = Imports {};
    for (auto const& [name, index]: names)
    {
        auto const& module = modules.at(index);
        imports.needs.push_back(module.interface.get());
        if (module.readable == Readable::Yes)
            imports.exports.emplace(name, module.interface);
        else
            imports.readable = Readable::No;
        imports.faulty.insert(module.faulty.begin(), module.faulty.end());
    }
    return imports;
}

EffectStep Checker::effectStepFor(EffectPlace place, Imports const& imports) const
{
    auto const stateOfModules = [&] {
        if (imports.readable == Readable::No)
            return ImportedModules::Unreadable;
        return imports.faulty.empty() ? ImportedModules::Right : ImportedModules::Faulty;
    };
    return { .checks = _effects, .place = place, .modules = stateOfModules() };
}

Checker::ProgramModule Checker::checkModule(ImportedModule& module,
                                            std::vector<ProgramModule> const& modules,
                                            std::vector<CheckResult>* results)
{
    auto imports = importsOf(module.imports, modules);
    auto const programModule = [&](KnownModule const& known) {
        auto faulty = std::move(imports.faulty);
        if (results != nullptr ? haveErrors(known.result->diagnostics) : known.diagnostics.hasErrors())
            faulty.insert(module.file.name);
        return ProgramModule { .interface = known.interface,
                               .readable = known.readable,
                               .faulty = std::move(faulty) };
    };

    forgetOldTexts(module.path, module.source);
    auto loading = listOf(module.diagnostics);
    auto& variants = _known[module.path];
    auto known = std::ranges::find_if(variants, [&](KnownModule const& variant) {
        return variant.name == module.name && variant.source == module.source
               && variant.needs == imports.needs && areEqual(variant.loading, loading);
    });
    if (known != variants.end() && (known->result || results == nullptr))
    {
        module.diagnostics = known->diagnostics;
        if (results != nullptr)
            results->push_back(*known->result);
        return programModule(*known);
    }

    auto [typed, ownership] =
        checkModuleFile(module, _catalogue, imports.exports, effectStepFor(EffectPlace::File, imports));
    ++_checkedModules;
    if (known == variants.end())
    {
        auto interface = sharedInterfaceOf(typed, ownership, module, imports.exports);
        _interfaces.push_back({ .interface = interface, .needs = imports.needs });
        variants.push_back({ .name = module.name,
                             .source = module.source,
                             .loading = std::move(loading),
                             .needs = imports.needs,
                             .interface = std::move(interface),
                             .readable = readabilityOf(module.source),
                             .diagnostics = module.diagnostics,
                             .result = {} });
        known = std::prev(variants.end());
    }
    if (results != nullptr)
    {
        auto result = resultFor(typed.resolved.file.name, module.name, module.source);
        result.diagnostics = listOf(module.diagnostics);
        result.faultyModules.assign(imports.faulty.begin(), imports.faulty.end());
        completeResult(result, typed, ownership, _catalogue, imports.exports, nullptr);
        results->push_back(result);
        known->result = std::move(result);
    }
    module.file = std::move(typed.resolved.file);
    return programModule(*known);
}

} // namespace endo::frontend
