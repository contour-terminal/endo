// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <iterator>
#include <ranges>
#include <string_view>
#include <tuple>

#include <frontend/Utf8.hpp>
#include <frontend/check/Checker.hpp>
#include <frontend/check/EffectInference.hpp>
#include <frontend/check/EffectRules.hpp>
#include <frontend/check/Endings.hpp>
#include <frontend/check/Exhaustiveness.hpp>
#include <frontend/check/FileKind.hpp>
#include <frontend/check/Lowering.hpp>
#include <frontend/check/Resolver.hpp>
#include <frontend/check/Rules.hpp>
#include <frontend/syntax/Parser.hpp>

namespace endo::frontend
{

namespace
{
    /// @param source The text of a file.
    /// @return The place of the first byte that is no UTF-8; nothing if there is none.
    [[nodiscard]] std::optional<SourceRange> findWrongByte(std::string_view source)
    {
        auto rest = source;
        if (rest.starts_with(ByteOrderMark))
            rest.remove_prefix(ByteOrderMark.size());
        auto line = uint32_t { 1 };
        auto column = uint32_t { 1 };
        while (!rest.empty())
        {
            auto const character = firstCharacterOf(rest);
            if (character.value == ReplacementCharacter && character.length == 1)
                return SourceRange {
                    .line = line, .column = column, .endLine = line, .endColumn = column + 1
                };
            rest.remove_prefix(character.length);
            ++column;
            if (character.value == U'\n')
            {
                ++line;
                column = 1;
            }
        }
        return std::nullopt;
    }

    /// @return A copy of what was reported.
    [[nodiscard]] std::vector<Diagnostic> listOf(Diagnostics const& diagnostics)
    {
        return diagnostics.all() | std::ranges::to<std::vector>();
    }

    /// @return Whether there is an error among diagnostics.
    [[nodiscard]] bool haveErrors(std::vector<Diagnostic> const& diagnostics)
    {
        return std::ranges::contains(diagnostics, Severity::Error, &Diagnostic::severity);
    }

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
                 .notChecked = {},
                 .manualResources = {},
                 .faultyModules = {},
                 .effects = {} };
    }
} // namespace

bool CheckResult::isCorrect() const
{
    return faultyModules.empty() && !haveErrors(diagnostics);
}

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

std::vector<CheckResult> Checker::check(std::string source, std::filesystem::path const& path)
{
    auto results = std::vector<CheckResult> {};
    auto file = examineWith(std::move(source), path, &results);
    auto result = resultFor(std::move(file.name), {}, std::move(file.source));
    result.diagnostics = std::move(file.diagnostics);
    result.faultyModules = std::move(file.faultyModules);
    complete(result, file.typed, file.imported);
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
    auto typed = runSteps(std::move(file),
                          source,
                          fileKindOf(path),
                          propertyAccessOf(path),
                          path.empty() ? EffectPlace::TypedLine : EffectPlace::File,
                          imports,
                          diagnostics);
    return { .name = name,
             .source = std::move(source),
             .typed = std::move(typed),
             .imported = std::move(imports.exports),
             .modules = std::move(graph),
             .diagnostics = listOf(diagnostics),
             .faultyModules = imports.faulty | std::ranges::to<std::vector>() };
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
        imports.faulty.insert(module.faulty.begin(), module.faulty.end());
    }
    return imports;
}

TypedFile Checker::runSteps(syntax::File file,
                            std::string_view source,
                            typedtree::FileKind kind,
                            PropertyAccess access,
                            EffectPlace place,
                            Imports const& imports,
                            Diagnostics& diagnostics) const
{
    auto const& imported = imports.exports;
    auto const name = file.name;
    auto names = resolve(std::move(file), kind, _catalogue, imported, diagnostics, access);
    auto typed = infer(std::move(names), _catalogue, imported, diagnostics);
    checkExhaustiveness(typed, _catalogue, imported, diagnostics);
    checkRules(typed, _catalogue, imported, diagnostics);
    if (auto const wrongByte = findWrongByte(source))
    {
        // Nothing else is worth reporting, since the file can be of any kind.
        diagnostics = Diagnostics { name };
        diagnostics.error(*wrongByte, "this is not valid UTF-8", "save the file as UTF-8");
    }
    // What has the wrong type can seem to have any effects, or none.
    if (_effects == EffectChecks::On && !diagnostics.hasErrors())
        examineEffects(typed, place, imports, diagnostics);
    // A mistake can be the reason why nothing uses a name.
    if (!diagnostics.hasErrors())
        for (auto const& unused: typed.resolved.unused)
            diagnostics.warning(unused.range,
                                std::format("'{}' is never used", unused.name),
                                "remove it, or let its name begin with '_'");
    return typed;
}

void Checker::examineEffects(TypedFile& file,
                             EffectPlace place,
                             Imports const& imports,
                             Diagnostics& diagnostics) const
{
    // A module with an error in its types tells nothing about its effects. That is reported there. Without an
    // error anywhere, what a module does not tell counts as if it could do anything.
    if (!imports.faulty.empty()
        && !std::ranges::all_of(imports.exports | std::views::values,
                                [](auto const& module) { return knowsEffects(*module); }))
        return;
    auto reports = Reports {};
    file.endings = findEndings(file, _catalogue, imports.exports, reports);
    file.effects = inferEffects(file, file.endings, _catalogue, imports.exports);
    checkEffects({ .file = file, .catalogue = _catalogue, .imported = imports.exports },
                 *file.effects,
                 file.endings,
                 place,
                 imports.faulty.empty() ? ImportedModules::Right : ImportedModules::Faulty,
                 reports);
    std::move(reports).moveTo(diagnostics);
}

void Checker::complete(CheckResult& result, TypedFile const& file, ModuleExports const& imported) const
{
    // What such a file seems to contain is not worth listing either, see runSteps().
    if (findWrongByte(result.source))
        return;
    result.notChecked = findNotChecked(file.resolved.file, file.resolved.kind);
    if (file.effects)
    {
        auto const& main = file.effects->main;
        result.effects = main.effects.own | main.complete;
        // The top-level code of a module has been checked then.
        std::erase_if(result.notChecked, [](NotChecked const& each) { return each.what == ModuleTopLevel; });
    }
    result.manualResources = findManualResources(file.resolved.file);
    if (!result.isCorrect())
        return;

    auto diagnostics = Diagnostics { result.file };
    auto tree = lower(file, _catalogue, imported, diagnostics);
    for (auto const& diagnostic: diagnostics.all())
    {
        if (diagnostic.cause == DiagnosticCause::NotSupported)
            result.notChecked.push_back({ .range = diagnostic.range,
                                          .what = diagnostic.message,
                                          .kind = NotCheckedKind::NotSupported });
        else
            result.diagnostics.push_back(diagnostic);
    }
    std::ranges::stable_sort(result.notChecked, {}, &NotChecked::range);
    if (tree && !haveErrors(result.diagnostics))
        result.tree = std::make_shared<typedtree::Tree const>(*std::move(tree));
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

    auto typed = runSteps(std::move(module.file),
                          module.source,
                          typedtree::FileKind::Module,
                          PropertyAccess::None,
                          EffectPlace::File,
                          imports,
                          module.diagnostics);
    ++_checkedModules;
    if (known == variants.end())
    {
        auto const readable = findWrongByte(module.source) ? Readable::No : Readable::Yes;
        auto interface = std::make_shared<ModuleInterface const>(
            readable == Readable::Yes ? interfaceOf(typed, module.name, imports.exports)
                                      : ModuleInterface {});
        _interfaces.push_back({ .interface = interface, .needs = imports.needs });
        variants.push_back({ .name = module.name,
                             .source = module.source,
                             .loading = std::move(loading),
                             .needs = imports.needs,
                             .interface = std::move(interface),
                             .readable = readable,
                             .diagnostics = module.diagnostics,
                             .result = {} });
        known = std::prev(variants.end());
    }
    if (results != nullptr)
    {
        auto result = resultFor(typed.resolved.file.name, module.name, module.source);
        result.diagnostics = listOf(module.diagnostics);
        result.faultyModules.assign(imports.faulty.begin(), imports.faulty.end());
        complete(result, typed, imports.exports);
        results->push_back(result);
        known->result = std::move(result);
    }
    module.file = std::move(typed.resolved.file);
    return programModule(*known);
}

} // namespace endo::frontend
