// SPDX-License-Identifier: Apache-2.0
#include <lsp/FileUri.hpp>
#include <lsp/Protocol.hpp>
#include <lsp/StrictLspServer.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <iterator>
#include <ranges>
#include <string_view>
#include <utility>

#include <frontend/check/FileNames.hpp>
#include <frontend/syntax/Table.hpp>
#include <ide/CallHierarchy.hpp>
#include <ide/Definition.hpp>
#include <ide/Occurrences.hpp>
#include <ide/Outline.hpp>
#include <ide/Rename.hpp>

/// @file StrictLspNavigation.cpp
/// The requests that lead from a name to other places, also in files that are not open.

namespace endo::lsp
{

using namespace frontend;

namespace
{
    using Json = nlohmann::json;

    /// The command of the editor that shows the places behind a code lens. Its arguments are the URI, the
    /// place of the function and the list of the locations.
    constexpr auto ShowReferences = std::string_view { "endo.showReferences" };

    /// How many symbols the editor gets for a word. It asks again when more of it is typed.
    constexpr auto MaxSymbols = std::size_t { 500 };

    /// How a kind of occurrence is shown.
    struct HighlightRow
    {
        ide::OccurrenceKind kind;    ///< The kind.
        DocumentHighlightKind shown; ///< What the editor shows for it.
    };

    constexpr auto HighlightRows = std::to_array<HighlightRow>({
        { .kind = ide::OccurrenceKind::Read, .shown = DocumentHighlightKind::Read },
        { .kind = ide::OccurrenceKind::Write, .shown = DocumentHighlightKind::Write },
        { .kind = ide::OccurrenceKind::Definition, .shown = DocumentHighlightKind::Write },
    });

    /// How something that is called is shown.
    struct CallRow
    {
        frontend::SymbolKind kind; ///< The kind.
        lsp::SymbolKind shown;     ///< What the editor shows for it.
    };

    constexpr auto CallRows = std::to_array<CallRow>({
        { .kind = frontend::SymbolKind::Function, .shown = lsp::SymbolKind::Function },
        { .kind = frontend::SymbolKind::Value, .shown = lsp::SymbolKind::Function },
        { .kind = frontend::SymbolKind::Local, .shown = lsp::SymbolKind::Function },
        { .kind = frontend::SymbolKind::Property, .shown = lsp::SymbolKind::Property },
        { .kind = frontend::SymbolKind::Module, .shown = lsp::SymbolKind::File },
    });

    /// Adds the entries that a query finds, and those inside of them.
    /// @param container The name of what is around them; empty at the top level.
    void addSymbols(Json& result,
                    SourceLines const& lines,
                    std::string const& uri,
                    std::vector<ide::OutlineEntry> const& entries,
                    std::string_view query,
                    std::string const& container)
    {
        for (auto const& entry: entries)
        {
            if (result.size() >= MaxSymbols)
                return;
            if (ide::isFoundBy(entry.name, query))
                result.push_back(SymbolInformation {
                    .name = entry.name,
                    .kind = symbolKindOf(entry.kind),
                    .location = { .uri = uri, .range = toProtocol(lines, entry.nameRange) },
                    .containerName = container.empty() ? std::nullopt : std::optional { container } });
            // What is inside of a function is of no interest elsewhere.
            if (entry.kind != ide::OutlineKind::Function)
                addSymbols(result, lines, uri, entry.children, query, entry.name);
        }
    }

    /// Finds the functions that get a code lens: all but those inside of others.
    void addFunctions(std::vector<ide::OutlineEntry const*>& result,
                      std::vector<ide::OutlineEntry> const& entries)
    {
        for (auto const& entry: entries)
        {
            if (entry.kind == ide::OutlineKind::Function)
                result.push_back(&entry);
            else if (entry.kind == ide::OutlineKind::Module)
                addFunctions(result, entry.children);
        }
    }

    [[nodiscard]] Json rangesOf(SourceLines const& lines, std::vector<SourceRange> const& ranges)
    {
        auto result = Json::array();
        for (auto const& range: ranges)
            result.push_back(toProtocol(lines, range));
        return result;
    }
} // namespace

// {{{ Several files

StrictLspServer::Project StrictLspServer::projectAround(std::string const& uri,
                                                        std::vector<std::string> const& words)
{
    auto project = Project {};
    auto const* const analysis = analysisOf(uri);
    if (analysis == nullptr)
        return project;
    auto const add = [&](std::filesystem::path path, Analysis const& each, std::string name) {
        project.files.push_back({ .path = std::move(path), .analysis = &each });
        project.uris.push_back(std::move(name));
    };
    // A document without a file has nothing to do with others.
    auto const own =
        analysis->path().empty() ? std::filesystem::path {} : _modules.canonical(analysis->path());
    add(own, *analysis, uri);
    if (own.empty())
        return project;

    auto const mentions = [&](std::string_view text) {
        return std::ranges::any_of(words, [&](std::string const& word) { return text.contains(word); });
    };
    auto known = std::vector { own };
    for (auto const& [other, document]: _documents)
    {
        if (document.path.empty())
            continue;
        auto path = _modules.canonical(document.path);
        // Two URIs can stand for one file.
        if (std::ranges::contains(known, path))
            continue;
        known.push_back(path);
        if (mentions(document.analysis.lines().source()))
            add(std::move(path), document.analysis, other);
    }
    for (auto const& path: _workspace.filesWith(own))
        if (!std::ranges::contains(known, path) && mentions(_workspace.textOf(path)))
            add(path, _workspace.analysisOf(path), uriOf(path));
    return project;
}

Analysis const* StrictLspServer::analysisOf(std::string const& uri)
{
    if (auto const document = _documents.find(uri); document != _documents.end())
        return &document->second.analysis;
    auto const path = pathFromUri(uri);
    if (path.empty())
        return nullptr;
    auto const file = _modules.canonical(path);
    return std::ranges::contains(_workspace.filesWith(file), file) ? &_workspace.analysisOf(file) : nullptr;
}

Json StrictLspServer::locationOf(Analysis const& analysis,
                                 std::string const& uri,
                                 DefinitionPlace const& place) const
{
    if (place.file == analysis.path())
        return Location { .uri = uri, .range = toProtocol(analysis.lines(), place.range) };
    auto const& modules = analysis.modules().modules;
    auto const module = std::ranges::find(modules, place.file, &ImportedModule::path);
    if (module == modules.end())
        return nullptr;
    return Location { .uri = uriOf(place.file),
                      .range = toProtocol(SourceLines { module->source }, place.range) };
}

// }}}
// {{{ Definitions and uses

Json StrictLspServer::definition(Json const& params)
{
    auto const* const document = documentOf(params);
    if (document == nullptr)
        return nullptr;
    auto const& analysis = document->analysis;
    auto const place = ide::definitionAt(analysis, positionIn(params, analysis.lines()));
    return place ? locationOf(analysis, uriIn(params), *place) : Json(nullptr);
}

Json StrictLspServer::typeDefinition(Json const& params)
{
    auto const* const document = documentOf(params);
    if (document == nullptr)
        return nullptr;
    auto const& analysis = document->analysis;
    auto const place = ide::typeDefinitionAt(analysis, positionIn(params, analysis.lines()));
    return place ? locationOf(analysis, uriIn(params), *place) : Json(nullptr);
}

Json StrictLspServer::documentHighlight(Json const& params)
{
    auto result = Json::array();
    auto const* const document = documentOf(params);
    if (document == nullptr)
        return result;
    auto const& lines = document->analysis.lines();
    for (auto const& [range, kind]: ide::occurrencesAt(document->analysis, positionIn(params, lines)))
    {
        auto const* const row = syntax::findRow(HighlightRows, kind, &HighlightRow::kind);
        result.push_back(
            DocumentHighlight { .range = toProtocol(lines, range),
                                .kind = row == nullptr ? DocumentHighlightKind::Text : row->shown });
    }
    return result;
}

Json StrictLspServer::references(Json const& params)
{
    auto result = Json::array();
    auto const* const document = documentOf(params);
    if (document == nullptr)
        return result;
    auto const& analysis = document->analysis;
    auto const* const name = analysis.nameAt(positionIn(params, analysis.lines()));
    if (name == nullptr)
        return result;
    auto const& symbol = *name->symbol;
    auto const words = ide::isSeenByOthers(symbol, analysis.path()) ? std::vector { symbol.name }
                                                                    : std::vector<std::string> {};
    auto const withDefinition = params.value(Json::json_pointer { "/context/includeDeclaration" }, true);
    auto const project = projectAround(uriIn(params), words);
    for (auto const& [file, occurrences]:
         ide::occurrencesIn(project.files, ide::SymbolKey { symbol, _modules }))
        for (auto const& [range, kind]: occurrences)
            if (withDefinition || kind != ide::OccurrenceKind::Definition)
                result.push_back(
                    Location { .uri = project.uris[file],
                               .range = toProtocol(project.files[file].analysis->lines(), range) });
    return result;
}

// }}}
// {{{ Rename

StrictLspServer::Answer StrictLspServer::prepareRename(Json const& params)
{
    auto const* const document = documentOf(params);
    if (document == nullptr)
        return nullptr;
    auto const& lines = document->analysis.lines();
    return ide::renameTargetAt(document->analysis, positionIn(params, lines))
        .transform([&](ide::RenameTarget const& target) {
            return Json { { "range", toProtocol(lines, target.range) }, { "placeholder", target.name } };
        });
}

StrictLspServer::Answer StrictLspServer::rename(Json const& params)
{
    auto const* const document = documentOf(params);
    if (document == nullptr)
        return nullptr;
    auto const& analysis = document->analysis;
    auto const position = positionIn(params, analysis.lines());
    auto const newName = params.at("newName").get<std::string>();
    auto const target = ide::renameTargetAt(analysis, position);
    if (!target)
        return std::unexpected { target.error() };

    auto const& symbol = *analysis.nameAt(position)->symbol;
    auto words = std::vector<std::string> {};
    if (ide::isSeenByOthers(symbol, analysis.path()))
    {
        // Without all files that could use it, some would be left with the old name.
        auto const file = _modules.canonical(symbol.definition->file);
        if (!_workspace.covers(file))
            return std::unexpected { std::format(
                "other files can use `{}` from {}: open the folder with all of them",
                target->name,
                pathForMessage(file)) };
        words = { target->name, newName };
    }
    auto const project = projectAround(uriIn(params), words);
    return ide::rename(
               { .files = project.files, .modules = _modules, .catalogue = _catalogue, .effects = _effects },
               0,
               position,
               newName)
        .transform([&](std::vector<ide::FileEdits> const& changes) {
            auto edits = std::map<std::string, Json> {};
            for (auto const& [file, ofFile]: changes)
                edits.emplace(project.uris[file], toProtocol(project.files[file].analysis->lines(), ofFile));
            return editOf(edits);
        });
}

// }}}
// {{{ Symbols of all files

Json StrictLspServer::workspaceSymbol(Json const& params)
{
    auto const query = params.at("query").get<std::string>();
    auto result = Json::array();
    auto open = std::vector<std::filesystem::path> {};
    for (auto const& [uri, document]: _documents)
    {
        if (!document.path.empty())
            open.push_back(_modules.canonical(document.path));
        addSymbols(result, document.analysis.lines(), uri, ide::outlineOf(document.analysis), query, {});
    }
    for (auto const& path: _workspace.files())
    {
        if (result.size() >= MaxSymbols)
            break;
        if (std::ranges::contains(open, path))
            continue;
        auto const& analysis = _workspace.analysisOf(path);
        addSymbols(result, analysis.lines(), uriOf(path), ide::outlineOf(analysis), query, {});
    }
    return result;
}

// }}}
// {{{ Calls

Json StrictLspServer::callItemJson(Analysis const& analysis,
                                   std::string const& uri,
                                   ide::CallItem const& item) const
{
    auto const place = locationOf(analysis, uri, item.place);
    if (place.is_null())
        return nullptr;
    auto const whole = locationOf(analysis, uri, { .file = item.place.file, .range = item.definition });
    auto const* const row = syntax::findRow(CallRows, item.kind, &CallRow::kind);
    auto const target = place["uri"].get<std::string>();
    return CallHierarchyItem { .name = item.name.empty() ? target.substr(target.rfind('/') + 1) : item.name,
                               .kind = row == nullptr ? lsp::SymbolKind::Function : row->shown,
                               .uri = target,
                               .range = whole["range"].get<Range>(),
                               .selectionRange = place["range"].get<Range>(),
                               .detail = {},
                               .data = {} };
}

Json StrictLspServer::prepareCallHierarchy(Json const& params)
{
    auto const* const document = documentOf(params);
    if (document == nullptr)
        return nullptr;
    auto const& analysis = document->analysis;
    auto const item = ide::callItemAt(analysis, positionIn(params, analysis.lines()));
    if (!item)
        return nullptr;
    auto json = callItemJson(analysis, uriIn(params), *item);
    return json.is_null() ? json : Json::array({ std::move(json) });
}

Json StrictLspServer::incomingCalls(Json const& params)
{
    auto const item = params.at("item").get<CallHierarchyItem>();
    auto result = Json::array();
    auto const* const analysis = analysisOf(item.uri);
    if (analysis == nullptr)
        return result;
    auto const function =
        ide::callItemAt(*analysis, fromProtocol(analysis->lines(), item.selectionRange.start));
    if (!function)
        return result;
    auto const project = projectAround(item.uri, { function->name });
    for (auto const& [caller, calls]: ide::callersOf(project.files, *function, _modules))
    {
        auto const file = std::ranges::find(project.files, caller.place.file, &ide::ProjectFile::path);
        auto const index = static_cast<std::size_t>(file - project.files.begin());
        auto own = caller;
        own.place.file = file->analysis->path();
        result.push_back(Json { { "from", callItemJson(*file->analysis, project.uris[index], own) },
                                { "fromRanges", rangesOf(file->analysis->lines(), calls) } });
    }
    return result;
}

Json StrictLspServer::outgoingCalls(Json const& params)
{
    auto const item = params.at("item").get<CallHierarchyItem>();
    auto result = Json::array();
    auto const* const analysis = analysisOf(item.uri);
    if (analysis == nullptr)
        return result;
    auto const function =
        ide::callItemAt(*analysis, fromProtocol(analysis->lines(), item.selectionRange.start));
    if (!function)
        return result;
    for (auto const& [callee, calls]: ide::calleesOf(*analysis, *function))
        if (auto to = callItemJson(*analysis, item.uri, callee); !to.is_null())
            result.push_back(
                Json { { "to", std::move(to) }, { "fromRanges", rangesOf(analysis->lines(), calls) } });
    return result;
}

// }}}
// {{{ Links and lenses

Json StrictLspServer::documentLink(Json const& params)
{
    auto result = Json::array();
    if (auto const* const document = documentOf(params))
        for (auto const& [range, file]: ide::moduleLinksOf(document->analysis))
            result.push_back(DocumentLink { .range = toProtocol(document->analysis.lines(), range),
                                            .target = uriOf(file),
                                            .tooltip = {},
                                            .data = {} });
    return result;
}

Json StrictLspServer::codeLens(Json const& params)
{
    auto result = Json::array();
    auto const* const document = documentOf(params);
    if (document == nullptr)
        return result;
    auto const outline = ide::outlineOf(document->analysis);
    auto functions = std::vector<ide::OutlineEntry const*> {};
    addFunctions(functions, outline);
    // To count the uses takes longer, so that is done for those on the screen, see resolveCodeLens().
    for (auto const* const function: functions)
        result.push_back(CodeLens { .range = toProtocol(document->analysis.lines(), function->nameRange),
                                    .command = {},
                                    .data = Json { { "uri", uriIn(params) } } });
    return result;
}

Json StrictLspServer::resolveCodeLens(Json const& params)
{
    auto lens = params;
    auto const uri = params.at("data").at("uri").get<std::string>();
    auto const start = params.at("range").at("start");
    auto const locations = references(Json { { "textDocument", Json { { "uri", uri } } },
                                             { "position", start },
                                             { "context", Json { { "includeDeclaration", false } } } });
    lens["command"] =
        LspCommand { .title =
                         std::format("{} reference{}", locations.size(), locations.size() == 1 ? "" : "s"),
                     .command = std::string { ShowReferences },
                     .arguments = Json::array({ uri, start, locations }) };
    return lens;
}

// }}}

} // namespace endo::lsp
