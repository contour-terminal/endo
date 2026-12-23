// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cassert>
#include <ranges>
#include <string_view>
#include <tuple>

#include <frontend/Utf8.hpp>
#include <frontend/check/Checker.hpp>
#include <frontend/check/Exhaustiveness.hpp>
#include <frontend/check/FileKind.hpp>
#include <frontend/check/Lowering.hpp>
#include <frontend/check/NotLowered.hpp>
#include <frontend/check/Resolver.hpp>
#include <frontend/check/Rules.hpp>
#include <frontend/syntax/Parser.hpp>
#include <typedtree/Validator.hpp>

namespace endo::frontend
{

namespace
{
    /// @param source The text of a file.
    /// @param file Its name.
    /// @return The error for the first byte that is no UTF-8; none if there is no such byte. Nothing else is
    ///         worth reporting then, since the file can be of any kind.
    [[nodiscard]] std::vector<Diagnostic> encodingErrors(std::string_view source, std::string const& file)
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
                return {
                    { .severity = Severity::Error,
                      .message = "this is not valid UTF-8",
                      .file = file,
                      .range = { .line = line, .column = column, .endLine = line, .endColumn = column + 1 },
                      .hint = "save the file as UTF-8" }
                };
            rest.remove_prefix(character.length);
            ++column;
            if (character.value == U'\n')
            {
                ++line;
                column = 1;
            }
        }
        return {};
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
            return std::tie(
                diagnostic.severity, diagnostic.message, diagnostic.file, diagnostic.range, diagnostic.hint);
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
    // An interface owns those that it refers to. A chain of imports can be longer than the calls of
    // destructors that fit on the stack, so each one goes before those that it needs.
    _known.clear();
    while (!_interfaces.empty())
        _interfaces.pop_back();
}

std::vector<CheckResult> Checker::check(std::string source, std::filesystem::path const& path)
{
    auto result = resultFor(pathForMessage(path), {}, std::move(source));
    auto ofModules = std::vector<CheckResult> {};
    result.diagnostics = encodingErrors(result.source, result.file);
    if (result.diagnostics.empty())
    {
        auto diagnostics = Diagnostics { result.file };
        auto file = syntax::parse(result.source, result.file, diagnostics);
        auto graph = loadImports(file, path, _modules, diagnostics);
        auto modules = std::vector<ProgramModule> {};
        for (auto& module: graph.modules)
        {
            auto checked = checkModule(std::move(module), modules, ofModules);
            modules.push_back(std::move(checked));
        }
        runSteps(std::move(file),
                 fileKindOf(path),
                 importsOf(graph.imports, modules),
                 std::move(diagnostics),
                 result);
    }
    // All diagnostics stay: this file was asked for.
    std::ignore = remember(path.empty() ? path : _modules.canonical(path), result);
    ofModules.insert(ofModules.begin(), std::move(result));
    return ofModules;
}

Checker::Imports Checker::importsOf(ModuleImports const& names, std::vector<ProgramModule> const& modules)
{
    auto imports = Imports {};
    for (auto const& [name, index]: names)
    {
        auto const& module = modules.at(index);
        if (module.interface)
            imports.exports.emplace(name, module.interface);
        imports.faulty.insert(module.faulty.begin(), module.faulty.end());
    }
    return imports;
}

TypedFile Checker::runSteps(syntax::File file,
                            typedtree::FileKind kind,
                            Imports const& imports,
                            Diagnostics diagnostics,
                            CheckResult& result) const
{
    result.notChecked = findNotChecked(file, kind);
    result.manualResources = findManualResources(file);
    result.faultyModules.assign(imports.faulty.begin(), imports.faulty.end());

    auto names = resolve(std::move(file), kind, _catalogue, imports.exports, diagnostics);
    auto typed = infer(std::move(names), _catalogue, imports.exports, diagnostics);
    checkExhaustiveness(typed, diagnostics);
    checkRules(typed, _catalogue, diagnostics);
    result.diagnostics = diagnostics.all() | std::ranges::to<std::vector>();
    if (result.isCorrect())
        addTree(typed, imports.exports, result);
    return typed;
}

void Checker::addTree(TypedFile const& file, ModuleExports const& imported, CheckResult& result) const
{
    auto diagnostics = Diagnostics { result.file };
    result.tree = lower(file, _catalogue, imported, diagnostics);
    for (auto const& diagnostic: diagnostics.all())
    {
        if (diagnostic.message.starts_with(NotLoweredPrefix))
            result.notChecked.push_back({ .range = diagnostic.range, .what = diagnostic.message });
        else
            result.diagnostics.push_back(diagnostic);
    }
    std::ranges::stable_sort(result.notChecked, {}, &NotChecked::range);
    if (haveErrors(result.diagnostics))
        result.tree.reset();
    assert(!result.tree || typedtree::validate(*result.tree).empty());
}

Checker::ProgramModule Checker::checkModule(ImportedModule module,
                                            std::vector<ProgramModule> const& modules,
                                            std::vector<CheckResult>& results)
{
    auto imports = importsOf(module.imports, modules);
    auto const file = module.file.name;
    auto const programModule = [&](std::shared_ptr<ModuleInterface const> interface, bool isFaulty) {
        auto faulty = std::move(imports.faulty);
        if (isFaulty)
            faulty.insert(file);
        return ProgramModule { .interface = std::move(interface), .faulty = std::move(faulty) };
    };

    auto loading = module.diagnostics.all() | std::ranges::to<std::vector>();
    auto& variants = _known[module.path];
    auto const known = std::ranges::find_if(variants, [&](KnownModule const& variant) {
        return variant.name == module.name && variant.source == module.source
               && variant.imports == imports.exports && areEqual(variant.loading, loading);
    });
    if (known != variants.end())
        return programModule(known->interface, known->isFaulty);

    auto result = resultFor(file, module.name, module.source);
    auto interface = std::shared_ptr<ModuleInterface const> {};
    result.diagnostics = encodingErrors(result.source, file);
    if (result.diagnostics.empty())
    {
        auto const typed = runSteps(std::move(module.file),
                                    typedtree::FileKind::Module,
                                    imports,
                                    std::move(module.diagnostics),
                                    result);
        interface = std::make_shared<ModuleInterface const>(interfaceOf(typed, module.name, imports.exports));
        _interfaces.push_back(interface);
        ++_checkedModules;
    }
    auto const isFaulty = haveErrors(result.diagnostics);
    variants.push_back({ .name = std::move(module.name),
                         .source = std::move(module.source),
                         .loading = std::move(loading),
                         .imports = std::move(imports.exports),
                         .interface = interface,
                         .isFaulty = isFaulty });

    auto news = remember(std::move(module.path), result);
    if (result.reported == Reported::Again)
        result.diagnostics = std::move(news);
    if (result.reported == Reported::First || !result.diagnostics.empty())
        results.push_back(std::move(result));
    return programModule(std::move(interface), isFaulty);
}

std::vector<Diagnostic> Checker::remember(std::filesystem::path path, CheckResult& result)
{
    if (path.empty())
        return result.diagnostics;
    auto const [report, isNew] = _reports.try_emplace({ std::move(path), result.source });
    result.reported = isNew ? Reported::First : Reported::Again;
    auto news = std::vector<Diagnostic> {};
    auto isNews = false;
    for (auto const& diagnostic: result.diagnostics)
    {
        // A note belongs to what stands in front of it.
        if (diagnostic.severity != Severity::Note)
            isNews = report->second.emplace(diagnostic.severity, diagnostic.range).second;
        if (isNews)
            news.push_back(diagnostic);
    }
    return news;
}

} // namespace endo::frontend
