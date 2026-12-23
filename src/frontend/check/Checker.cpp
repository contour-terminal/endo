// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <iterator>
#include <ranges>
#include <string_view>
#include <tuple>

#include <frontend/Utf8.hpp>
#include <frontend/check/Checker.hpp>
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
                            diagnostic.cause);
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
                 .reported = {} };
    }
} // namespace

bool CheckResult::isCorrect() const
{
    return faultyModules.empty() && !haveErrors(diagnostics);
}

Checker::Checker(Catalogue const& catalogue, ModuleSource& modules):
    _catalogue { catalogue }, _modules { modules }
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

void Checker::forgetOutdated(ImportedModule const& latest)
{
    auto const versions = _known.find(latest.path);
    if (versions == _known.end())
        return;
    auto outdated = std::set<ModuleInterface const*> {};
    for (auto const& version: versions->second)
    {
        if (version.source == latest.source && version.notLoaded == latest.notLoaded)
            continue;
        outdated.insert(version.interface.get());
        // For another text there is a new report anyway, or there is one already.
        if (auto const report = _reports.find(latest.path);
            report != _reports.end() && version.source == latest.source)
            report->second.places.clear();
    }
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
    for (auto& [path, modules]: _known)
    {
        auto const count = std::erase_if(
            modules, [&](KnownModule const& module) { return outdated.contains(module.interface.get()); });
        if (auto const report = _reports.find(path);
            count != 0 && path != latest.path && report != _reports.end())
            report->second.places.clear();
    }
    release(std::move(released));
}

std::vector<CheckResult> Checker::check(std::string source, std::filesystem::path const& path)
{
    auto ofModules = std::vector<CheckResult> {};
    auto file =
        examineWith(std::move(source),
                    path,
                    [&](ImportedModule const& module, TypedFile const& typed, Imports const& imports) {
                        auto result = resultFor(typed.resolved.file.name, module.name, module.source);
                        result.diagnostics = listOf(module.diagnostics);
                        result.faultyModules.assign(imports.faulty.begin(), imports.faulty.end());
                        complete(result, typed, imports.exports);
                        auto const isFaulty = haveErrors(result.diagnostics);

                        auto news = remember(module.path, result);
                        if (result.reported == Reported::Again)
                            result.diagnostics = std::move(news);
                        if (result.reported == Reported::First || !result.diagnostics.empty())
                            ofModules.push_back(std::move(result));
                        return isFaulty;
                    });

    auto result = resultFor(std::move(file.name), {}, std::move(file.source));
    result.diagnostics = std::move(file.diagnostics);
    result.faultyModules = std::move(file.faultyModules);
    complete(result, file.typed, file.imported);
    // All diagnostics stay: this file was asked for.
    std::ignore = remember(path.empty() ? path : _modules.canonical(path), result);
    ofModules.insert(ofModules.begin(), std::move(result));
    return ofModules;
}

ExaminedFile Checker::examine(std::string source, std::filesystem::path const& path)
{
    return examineWith(std::move(source), path, {});
}

ExaminedFile Checker::examineWith(std::string source,
                                  std::filesystem::path const& path,
                                  ModuleVisitor const& visit)
{
    _modules.forgetFiles();
    auto const name = pathForMessage(path);
    auto diagnostics = Diagnostics { name };
    auto file = syntax::parse(source, name, diagnostics);
    auto graph = loadImports(file, path, _modules, diagnostics);
    auto modules = std::vector<ProgramModule> {};
    for (auto& module: graph.modules)
    {
        auto checked = checkModule(module, modules, visit);
        modules.push_back(std::move(checked));
    }
    auto imports = importsOf(graph.imports, modules);
    auto typed = runSteps(std::move(file), source, fileKindOf(path), imports.exports, diagnostics);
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
                            ModuleExports const& imported,
                            Diagnostics& diagnostics) const
{
    auto const name = file.name;
    auto names = resolve(std::move(file), kind, _catalogue, imported, diagnostics);
    auto typed = infer(std::move(names), _catalogue, imported, diagnostics);
    checkExhaustiveness(typed, diagnostics);
    checkRules(typed, _catalogue, diagnostics);
    if (auto const place = findWrongByte(source))
    {
        // Nothing else is worth reporting, since the file can be of any kind.
        diagnostics = Diagnostics { name };
        diagnostics.error(*place, "this is not valid UTF-8", "save the file as UTF-8");
    }
    return typed;
}

void Checker::complete(CheckResult& result, TypedFile const& file, ModuleExports const& imported) const
{
    result.notChecked = findNotChecked(file.resolved.file, file.resolved.kind);
    result.manualResources = findManualResources(file.resolved.file);
    if (!result.isCorrect())
        return;

    auto diagnostics = Diagnostics { result.file };
    result.tree = lower(file, _catalogue, imported, diagnostics);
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
    if (haveErrors(result.diagnostics))
        result.tree.reset();
}

Checker::ProgramModule Checker::checkModule(ImportedModule& module,
                                            std::vector<ProgramModule> const& modules,
                                            ModuleVisitor const& visit)
{
    auto imports = importsOf(module.imports, modules);
    auto const programModule = [&](KnownModule const& known) {
        auto faulty = std::move(imports.faulty);
        if (known.isFaulty)
            faulty.insert(module.file.name);
        return ProgramModule { .interface = known.interface,
                               .readable = known.readable,
                               .faulty = std::move(faulty) };
    };

    forgetOutdated(module);
    auto loading = listOf(module.diagnostics);
    auto& variants = _known[module.path];
    auto known = std::ranges::find_if(variants, [&](KnownModule const& variant) {
        return variant.name == module.name && variant.source == module.source
               && variant.needs == imports.needs && areEqual(variant.loading, loading);
    });
    if (known != variants.end() && (known->isReported || !visit))
    {
        module.diagnostics = known->diagnostics;
        return programModule(*known);
    }

    auto typed = runSteps(std::move(module.file),
                          module.source,
                          typedtree::FileKind::Module,
                          imports.exports,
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
                             .notLoaded = module.notLoaded,
                             .loading = std::move(loading),
                             .needs = imports.needs,
                             .interface = std::move(interface),
                             .readable = readable,
                             .diagnostics = module.diagnostics,
                             .isFaulty = module.diagnostics.hasErrors(),
                             .isReported = false });
        known = std::prev(variants.end());
    }
    if (visit)
    {
        known->isFaulty = visit(module, typed, imports);
        known->isReported = true;
    }
    module.file = std::move(typed.resolved.file);
    return programModule(*known);
}

std::vector<Diagnostic> Checker::remember(std::filesystem::path path, CheckResult& result)
{
    if (path.empty())
        return result.diagnostics;
    auto const [entry, isNewFile] = _reports.try_emplace(std::move(path));
    auto& report = entry->second;
    auto const isNew = isNewFile || report.source != result.source;
    if (isNew)
        report = Report { .source = result.source, .places = {} };
    result.reported = isNew ? Reported::First : Reported::Again;
    auto news = std::vector<Diagnostic> {};
    auto isNews = false;
    for (auto const& diagnostic: result.diagnostics)
    {
        // A note belongs to what stands in front of it.
        if (diagnostic.severity != Severity::Note)
            isNews = report.places.emplace(diagnostic.severity, diagnostic.range).second;
        if (isNews)
            news.push_back(diagnostic);
    }
    return news;
}

} // namespace endo::frontend
