// SPDX-License-Identifier: Apache-2.0
#include <editor-protocol/JsonTransport.hpp>

#include <lsp/FileUri.hpp>
#include <lsp/LspTypes.hpp>
#include <lsp/MessageQueue.hpp>
#include <lsp/StrictLspServer.hpp>

#include <core/Utf8Path.hpp>
#include <core/platform/FileUri.hpp>
#include <core/platform/PathUtils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <exception>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <format/StrictFormatter.hpp>
#include <frontend/Fixes.hpp>
#include <frontend/syntax/Table.hpp>
#include <ide/Completion.hpp>
#include <ide/Definition.hpp>
#include <ide/Documentation.hpp>
#include <ide/Hover.hpp>

namespace endo::lsp
{

using namespace frontend;
using editor_protocol::ErrorCode;
using editor_protocol::makeErrorResponse;
using editor_protocol::makeNotification;
using editor_protocol::makeResponse;
using editor_protocol::writeMessage;

// {{{ Modules that are open

void OpenModules::set(std::filesystem::path const& path, std::string text)
{
    _texts.insert_or_assign(_files.canonical(path), std::move(text));
}

void OpenModules::remove(std::filesystem::path const& path)
{
    _texts.erase(_files.canonical(path));
}

std::expected<LoadedModule, ImportError> OpenModules::load(std::string_view moduleName,
                                                           std::filesystem::path const& importer)
{
    return _files.load(moduleName, importer).transform([this](LoadedModule module) {
        if (auto const open = _texts.find(module.path); open != _texts.end())
            module.source = open->second;
        return module;
    });
}

std::filesystem::path OpenModules::canonical(std::filesystem::path const& path) const
{
    return _files.canonical(path);
}

std::vector<std::string> OpenModules::namesIn(std::string_view folder, std::filesystem::path const& importer)
{
    return _files.namesIn(folder, importer);
}

void OpenModules::forgetFiles()
{
    _files.forgetFiles();
}

// }}}

namespace
{
    using Json = nlohmann::json;

    // {{{ Places

    [[nodiscard]] Position toProtocol(SourceLines const& lines, SourcePosition position)
    {
        auto const place = lines.toUtf16(position);
        return { .line = static_cast<int>(place.line), .character = static_cast<int>(place.character) };
    }

    [[nodiscard]] Range toProtocol(SourceLines const& lines, SourceRange const& range)
    {
        return { .start = toProtocol(lines, startOf(range)), .end = toProtocol(lines, endOf(range)) };
    }

    /// @return The place that a request is about.
    [[nodiscard]] SourcePosition positionIn(Json const& params, SourceLines const& lines)
    {
        auto const position = params.at("position").get<Position>();
        return lines.fromUtf16({ .line = static_cast<uint32_t>(std::max(position.line, 0)),
                                 .character = static_cast<uint32_t>(std::max(position.character, 0)) });
    }

    [[nodiscard]] std::string uriIn(Json const& params)
    {
        return params.at("textDocument").at("uri").get<std::string>();
    }

    // }}}
    // {{{ Diagnostics

    [[nodiscard]] DiagnosticSeverity toProtocol(Severity severity) noexcept
    {
        switch (severity)
        {
            case Severity::Error: return DiagnosticSeverity::Error;
            case Severity::Warning: return DiagnosticSeverity::Warning;
            case Severity::Note: return DiagnosticSeverity::Information;
        }
        return DiagnosticSeverity::Error;
    }

    /// A diagnostic, and how the editor sees it.
    struct PublishedDiagnostic
    {
        frontend::Diagnostic const* source {}; ///< The diagnostic; never null.
        Json json;                             ///< The same for the editor, with the notes that belong to it.
    };

    [[nodiscard]] std::vector<PublishedDiagnostic> publishedIn(std::string const& uri,
                                                               Analysis const& analysis)
    {
        auto const& lines = analysis.lines();
        auto result = std::vector<PublishedDiagnostic> {};
        for (auto const& diagnostic: analysis.diagnostics())
        {
            auto const range = toProtocol(lines, diagnostic.range);
            // A note belongs to what stands in front of it.
            if (diagnostic.severity == Severity::Note && !result.empty())
            {
                result.back().json["relatedInformation"].push_back(
                    Json { { "location", Location { .uri = uri, .range = range } },
                           { "message", diagnostic.message } });
                continue;
            }
            auto message = diagnostic.message;
            if (!diagnostic.hint.empty())
                message += "\nhint: " + diagnostic.hint;
            result.push_back({ .source = &diagnostic,
                               .json = lsp::Diagnostic { .range = range,
                                                         .severity = toProtocol(diagnostic.severity),
                                                         .source = "endo",
                                                         .message = std::move(message),
                                                         .data = {} } });
        }
        return result;
    }

    /// @return The diagnostics of a document for the editor.
    [[nodiscard]] Json diagnosticsIn(std::string const& uri, Analysis const& analysis)
    {
        auto result = Json::array();
        for (auto& each: publishedIn(uri, analysis))
            result.push_back(std::move(each.json));
        return result;
    }

    // }}}
    // {{{ Corrections

    /// The only kind of action that there is.
    constexpr auto QuickFix = std::string_view { "quickfix" };

    /// @return Whether the editor asks for corrections. It can name kinds, and an empty one stands for all.
    [[nodiscard]] bool wantsCorrections(Json const& params)
    {
        auto const only = Json::json_pointer { "/context/only" };
        // Some editors write what they leave out as null.
        return !params.contains(only) || params.at(only).is_null()
               || std::ranges::any_of(params.at(only), [](Json const& kind) {
                      auto const name = kind.get<std::string>();
                      return name.empty() || name == QuickFix;
                  });
    }

    /// @return Whether two ranges have a place in common, if only where one ends and the other starts.
    [[nodiscard]] bool touch(Range const& left, Range const& right)
    {
        auto const place = [](Position const& position) {
            return std::pair { position.line, position.character };
        };
        return place(left.start) <= place(right.end) && place(right.start) <= place(left.end);
    }

    /// @return The changes that make the same text as applyFixes() does for this diagnostic alone.
    [[nodiscard]] std::vector<lsp::TextEdit> correctionOf(SourceLines const& lines,
                                                          frontend::Diagnostic const& diagnostic)
    {
        auto const corrected = correctText(lines.source(), std::span { &diagnostic, 1 });
        auto edits = std::vector<lsp::TextEdit> {};
        // How far the old and the new text are copied.
        auto oldEnd = std::size_t { 0 };
        auto newEnd = std::size_t { 0 };
        for (auto const& part: corrected.parts)
        {
            newEnd += part.begin - oldEnd;
            edits.push_back({ .range = { .start = toProtocol(lines, lines.positionAt(part.begin)),
                                         .end = toProtocol(lines, lines.positionAt(part.end)) },
                              .newText = corrected.text.substr(newEnd, part.length) });
            newEnd += part.length;
            oldEnd = part.end;
        }
        return edits;
    }

    // }}}
    // {{{ Completion

    /// How a kind of candidate is shown.
    struct KindRow
    {
        ide::CandidateKind kind;   ///< The kind.
        CompletionItemKind symbol; ///< What the editor shows for it.
    };

    constexpr auto KindRows = std::to_array<KindRow>({
        { .kind = ide::CandidateKind::Local, .symbol = CompletionItemKind::Variable },
        { .kind = ide::CandidateKind::Value, .symbol = CompletionItemKind::Variable },
        { .kind = ide::CandidateKind::Function, .symbol = CompletionItemKind::Function },
        { .kind = ide::CandidateKind::Property, .symbol = CompletionItemKind::Property },
        { .kind = ide::CandidateKind::Type, .symbol = CompletionItemKind::Constructor },
        { .kind = ide::CandidateKind::Case, .symbol = CompletionItemKind::EnumMember },
        { .kind = ide::CandidateKind::Field, .symbol = CompletionItemKind::Field },
        { .kind = ide::CandidateKind::Module, .symbol = CompletionItemKind::Module },
        { .kind = ide::CandidateKind::Keyword, .symbol = CompletionItemKind::Keyword },
        { .kind = ide::CandidateKind::Command, .symbol = CompletionItemKind::Function },
    });

    [[nodiscard]] CompletionItemKind symbolOf(ide::CandidateKind kind)
    {
        auto const* const row = syntax::findRow(KindRows, kind, &KindRow::kind);
        return row == nullptr ? CompletionItemKind::Text : row->symbol;
    }

    /// What has to stand in front of a space so that it asks for candidates. Others would be in the way.
    constexpr auto FrontsOfSpace = std::to_array<std::string_view>({ "|>", "import", "open" });

    /// @return Whether a request was made by a space that nobody expects candidates behind.
    [[nodiscard]] bool isUnwanted(Json const& params, SourceLines const& lines, SourcePosition position)
    {
        auto const context = params.find("context");
        if (context == params.end() || context->value("triggerCharacter", std::string {}) != " ")
            return false;
        auto const offset = lines.offsetOf(position);
        auto const start = lines.offsetOf({ .line = position.line, .column = 1 });
        auto front = std::string_view { lines.source() }.substr(start, offset - start);
        while (front.ends_with(' '))
            front.remove_suffix(1);
        return std::ranges::none_of(FrontsOfSpace,
                                    [&](std::string_view each) { return front.ends_with(each); });
    }

    // }}}
} // namespace

StrictLspServer::StrictLspServer(std::istream& input,
                                 std::ostream& output,
                                 core::platform::FileSystem const& files,
                                 std::vector<std::filesystem::path> searchPaths,
                                 std::string_view version,
                                 EffectChecks effects):
    _input { input },
    _output { output },
    _catalogue { Catalogue::builtIn() },
    _files { files, std::move(searchPaths) },
    _version { version },
    _modules { _files },
    _analyzer { _catalogue, _modules, effects }
{
}

int StrictLspServer::run()
{
    auto messages = MessageQueue { _input };
    auto isShutDown = false;
    while (_stage != Stage::Ended)
    {
        auto const message = messages.next();
        if (!message)
            break;
        if (message->is_discarded())
            writeMessage(_output, makeErrorResponse(nullptr, ErrorCode::ParseError, "This is no JSON"));
        else if (!message->is_object())
            writeMessage(_output,
                         makeErrorResponse(nullptr, ErrorCode::InvalidRequest, "A message is an object"));
        // Whoever types faster than a document is analysed would wait for all texts in between.
        else if (!messages.isOutdated(*message))
            dispatch(*message);
        isShutDown = isShutDown || _stage == Stage::ShuttingDown;
    }
    return isShutDown ? 0 : 1;
}

// {{{ Messages

struct StrictLspServer::RequestRule
{
    std::string_view method;                      ///< The name of the request.
    Json (StrictLspServer::*answer)(Json const&); ///< Makes the result from the parameters.
};

struct StrictLspServer::NotificationRule
{
    std::string_view method;                      ///< The name of the notification.
    void (StrictLspServer::*handle)(Json const&); ///< Does what it asks for.
};

Json StrictLspServer::answer(Json const& id, std::string const& method, Json const& params)
{
    static constexpr auto Rules = std::to_array<RequestRule>({
        { .method = "initialize", .answer = &StrictLspServer::initialize },
        { .method = "shutdown", .answer = &StrictLspServer::shutdown },
        { .method = "textDocument/hover", .answer = &StrictLspServer::hover },
        { .method = "textDocument/codeAction", .answer = &StrictLspServer::codeAction },
        { .method = "textDocument/definition", .answer = &StrictLspServer::definition },
        { .method = "textDocument/completion", .answer = &StrictLspServer::completion },
        { .method = "completionItem/resolve", .answer = &StrictLspServer::resolveCompletion },
        { .method = "textDocument/formatting", .answer = &StrictLspServer::formatting },
    });
    if (_stage == Stage::Connected && method != "initialize")
        return makeErrorResponse(id, ErrorCode::ServerNotInitialized, "Server not yet initialized");
    if (_stage == Stage::ShuttingDown)
        return makeErrorResponse(id, ErrorCode::InvalidRequest, "The server is shutting down");
    if (_stage != Stage::Connected && method == "initialize")
        return makeErrorResponse(id, ErrorCode::InvalidRequest, "The server is initialized already");
    auto const* const rule = syntax::findRow(Rules, method, &RequestRule::method);
    if (rule == nullptr)
        return makeErrorResponse(id, ErrorCode::MethodNotFound, "Method not found: " + method);
    // The JSON library reports a member that is missing, or of another type, as an exception.
    try
    {
        return makeResponse(id, (this->*rule->answer)(params));
    }
    catch (Json::exception const& error)
    {
        return makeErrorResponse(id, ErrorCode::InvalidParams, error.what());
    }
    catch (std::exception const& error)
    {
        return makeErrorResponse(id, ErrorCode::InternalError, error.what());
    }
}

void StrictLspServer::dispatch(Json const& message)
{
    static constexpr auto Rules = std::to_array<NotificationRule>({
        { .method = "initialized", .handle = &StrictLspServer::initialized },
        { .method = "exit", .handle = &StrictLspServer::exit },
        { .method = "textDocument/didOpen", .handle = &StrictLspServer::didOpen },
        { .method = "textDocument/didChange", .handle = &StrictLspServer::didChange },
        { .method = "textDocument/didSave", .handle = &StrictLspServer::didSave },
        { .method = "textDocument/didClose", .handle = &StrictLspServer::didClose },
        { .method = "workspace/didChangeWatchedFiles", .handle = &StrictLspServer::didChangeWatchedFiles },
    });
    // What has no method is the answer to a request of the server, which needs none of them.
    if (!message.contains("method") || !message["method"].is_string())
        return;
    auto const method = message["method"].get<std::string>();
    auto const params = message.value("params", Json::object());
    if (message.contains("id"))
    {
        writeMessage(_output, answer(message["id"], method, params));
        return;
    }
    auto const* const rule = syntax::findRow(Rules, method, &NotificationRule::method);
    if (rule == nullptr || (_stage != Stage::Initialized && method != "exit"))
        return;
    try
    {
        (this->*rule->handle)(params);
    }
    catch (std::exception const&)
    {
        // There is no answer to a notification that could tell this.
        return;
    }
}

// }}}
// {{{ The connection

Json StrictLspServer::initialize(Json const& params)
{
    _stage = Stage::Initialized;
    auto const watching =
        Json::json_pointer { "/capabilities/workspace/didChangeWatchedFiles/dynamicRegistration" };
    _canWatchFiles = params.is_object() && params.value(watching, false);
    auto const versions = Json::json_pointer { "/capabilities/workspace/workspaceEdit/documentChanges" };
    _takesVersions = params.is_object() && params.value(versions, false);
    constexpr auto WholeText = 1;
    return Json {
        { "capabilities",
          Json {
              { "textDocumentSync",
                Json { { "openClose", true }, { "change", WholeText }, { "save", true } } },
              { "hoverProvider", true },
              { "codeActionProvider", Json { { "codeActionKinds", Json::array({ QuickFix }) } } },
              { "definitionProvider", true },
              { "documentFormattingProvider", true },
              { "completionProvider",
                Json { { "triggerCharacters", Json::array({ ".", " " }) }, { "resolveProvider", true } } },
          } },
        { "serverInfo", Json { { "name", "endo-lsp" }, { "version", _version } } },
    };
}

void StrictLspServer::initialized(Json const& /*params*/)
{
    if (!_canWatchFiles)
        return;
    // Without this, a module that another program changes is known only after something is saved.
    writeMessage(
        _output,
        Json {
            { "jsonrpc", "2.0" },
            { "id", "watch-files" },
            { "method", "client/registerCapability" },
            { "params",
              Json {
                  { "registrations",
                    Json::array({ Json {
                        { "id", "watch-files" },
                        { "method", "workspace/didChangeWatchedFiles" },
                        { "registerOptions",
                          Json { { "watchers",
                                   Json::array({ Json { { "globPattern", "**/*.endo" } } }) } } } } }) } } },
        });
}

Json StrictLspServer::formatting(Json const& params)
{
    auto const* const document = documentOf(params);
    if (document == nullptr)
        return Json::array();
    auto const& lines = document->analysis.lines();
    auto const result = format::formatStrict(lines.source(), core::pathToUtf8(document->path));
    // A text with a mistake stays as it is, without an error: an editor asks on every save.
    if (!result || result->text == lines.source())
        return Json::array();
    // What the formatter got wrong is for the log of the editor.
    if (!result->faults.empty())
        writeMessage(
            _output,
            makeNotification("window/logMessage", Json { { "type", 2 }, { "message", result->faults } }));
    auto const whole = Range { .start = { .line = 0, .character = 0 },
                               .end = toProtocol(lines, lines.positionAt(lines.source().size())) };
    return Json::array({ TextEdit { .range = whole, .newText = result->text } });
}

Json StrictLspServer::shutdown(Json const& /*params*/)
{
    _stage = Stage::ShuttingDown;
    return nullptr;
}

void StrictLspServer::exit(Json const& /*params*/)
{
    _stage = Stage::Ended;
}

// }}}
// {{{ Documents

void StrictLspServer::analyse(std::string const& uri,
                              std::filesystem::path const& path,
                              std::string text,
                              std::optional<int> version)
{
    auto document =
        Document { .path = path, .analysis = _analyzer.analyze(path, std::move(text)), .version = version };
    publish(uri, diagnosticsIn(uri, document.analysis));
    _documents.insert_or_assign(uri, std::move(document));
}

void StrictLspServer::update(std::string const& uri, std::string text, std::optional<int> version)
{
    auto const path = pathFromUri(uri);
    if (path.empty())
    {
        analyse(uri, path, std::move(text), version);
        return;
    }
    auto const file = _modules.canonical(path);
    _modules.set(path, text);
    _analyzer.textChanged(file);
    analyse(uri, path, std::move(text), version);

    auto importers = std::vector<std::string> {};
    for (auto const& [other, document]: _documents)
        if (other != uri
            && std::ranges::contains(document.analysis.modules().modules, file, &ImportedModule::path))
            importers.push_back(other);
    for (auto const& importer: importers)
    {
        auto const& document = _documents.at(importer);
        analyse(importer,
                std::filesystem::path { document.path },
                document.analysis.lines().source(),
                document.version);
    }
}

void StrictLspServer::updateAll()
{
    auto const uris = _documents | std::views::keys | std::ranges::to<std::vector>();
    for (auto const& uri: uris)
    {
        auto const& document = _documents.at(uri);
        analyse(uri,
                std::filesystem::path { document.path },
                document.analysis.lines().source(),
                document.version);
    }
}

void StrictLspServer::didOpen(Json const& params)
{
    auto const document = params.at("textDocument").get<TextDocumentItem>();
    update(document.uri, document.text, document.version);
}

void StrictLspServer::didChange(Json const& params)
{
    if (documentOf(params) == nullptr)
        return;
    auto const& changes = params.at("contentChanges");
    // Each one has the whole text, so only the last one counts.
    if (changes.empty())
        return;
    auto const& document = params.at("textDocument");
    auto const version = document.find("version");
    update(uriIn(params),
           changes.back().at("text").get<std::string>(),
           version != document.end() && version->is_number_integer() ? std::optional { version->get<int>() }
                                                                     : std::nullopt);
}

void StrictLspServer::didSave(Json const& /*params*/)
{
    _analyzer.filesChanged();
    updateAll();
}

void StrictLspServer::didClose(Json const& params)
{
    auto const uri = uriIn(params);
    _documents.erase(uri);
    publish(uri, Json::array());
    if (auto const path = pathFromUri(uri); !path.empty())
    {
        _modules.remove(path);
        _analyzer.textChanged(path);
        updateAll();
    }
}

void StrictLspServer::didChangeWatchedFiles(Json const& params)
{
    auto paths = std::vector<std::filesystem::path> {};
    for (auto const& change: params.at("changes"))
        paths.push_back(pathFromUri(change.at("uri").get<std::string>()));
    _analyzer.filesChanged(paths);
    updateAll();
}

StrictLspServer::Document const* StrictLspServer::documentOf(Json const& params) const
{
    auto const found = _documents.find(uriIn(params));
    return found == _documents.end() ? nullptr : &found->second;
}

std::string StrictLspServer::uriOf(std::filesystem::path const& path) const
{
    for (auto const& [uri, document]: _documents)
        if (!document.path.empty() && _modules.canonical(document.path) == path)
            return uri;
    return core::platform::fileUri(core::platform::normalizePath(core::pathToUtf8(path)), {});
}

// }}}
// {{{ Diagnostics

void StrictLspServer::publish(std::string const& uri, Json diagnostics)
{
    writeMessage(_output,
                 makeNotification("textDocument/publishDiagnostics",
                                  Json { { "uri", uri }, { "diagnostics", std::move(diagnostics) } }));
}

// }}}
// {{{ Requests about a place

Json StrictLspServer::hover(Json const& params)
{
    auto const* const document = documentOf(params);
    if (document == nullptr)
        return nullptr;
    auto const& lines = document->analysis.lines();
    auto const found = ide::hoverAt(document->analysis, positionIn(params, lines));
    if (!found)
        return nullptr;
    return lsp::Hover { .contents = MarkupContent { .value = ide::toMarkdown(*found) },
                        .range = toProtocol(lines, found->range) };
}

Json StrictLspServer::editOf(std::string const& uri, Document const& document, Json edits) const
{
    if (!_takesVersions)
        return Json { { "changes", Json { { uri, std::move(edits) } } } };
    // With its version, the editor can refuse changes of a text that is no longer there.
    auto const version = document.version ? Json(*document.version) : Json(nullptr);
    return Json { { "documentChanges",
                    Json::array({ Json { { "textDocument", Json { { "uri", uri }, { "version", version } } },
                                         { "edits", std::move(edits) } } }) } };
}

Json StrictLspServer::codeAction(Json const& params)
{
    auto const* const document = documentOf(params);
    auto actions = Json::array();
    if (document == nullptr || !wantsCorrections(params))
        return actions;
    auto const uri = uriIn(params);
    auto const range = params.at("range").get<Range>();
    auto const& lines = document->analysis.lines();
    for (auto const& [diagnostic, json]: publishedIn(uri, document->analysis))
    {
        // Without a certain correction there is only the hint in the message.
        if (diagnostic->fix.empty() || !touch(toProtocol(lines, diagnostic->range), range))
            continue;
        auto action = Json(CodeAction { .title = diagnostic->hint.empty() ? "correct: " + diagnostic->message
                                                                          : diagnostic->hint,
                                        .kind = std::string { QuickFix },
                                        .edit = {},
                                        .diagnostics = {},
                                        .isPreferred = true,
                                        .data = {} });
        // As it was sent, so that the editor knows which one is meant.
        action["diagnostics"] = Json::array({ json });
        action["edit"] = editOf(uri, *document, correctionOf(lines, *diagnostic));
        actions.push_back(std::move(action));
    }
    return actions;
}

Json StrictLspServer::definition(Json const& params)
{
    auto const* const document = documentOf(params);
    if (document == nullptr)
        return nullptr;
    auto const& analysis = document->analysis;
    auto const place = ide::definitionAt(analysis, positionIn(params, analysis.lines()));
    if (!place)
        return nullptr;
    if (place->file == analysis.path())
        return Location { .uri = uriIn(params), .range = toProtocol(analysis.lines(), place->range) };
    auto const& modules = analysis.modules().modules;
    auto const module = std::ranges::find(modules, place->file, &ImportedModule::path);
    if (module == modules.end())
        return nullptr;
    return Location { .uri = uriOf(place->file),
                      .range = toProtocol(SourceLines { module->source }, place->range) };
}

Json StrictLspServer::completion(Json const& params)
{
    auto const* const document = documentOf(params);
    if (document == nullptr)
        return Json::array();
    auto const& lines = document->analysis.lines();
    auto const position = positionIn(params, lines);
    if (isUnwanted(params, lines, position))
        return Json::array();
    auto const found = ide::completionsAt(_analyzer, _catalogue, document->path, lines, position);
    auto const range = Json(toProtocol(lines, found.spot.replaced));
    auto result = Json::array();
    for (auto const& candidate: found.candidates)
    {
        auto item = Json(LspCompletionItem { .label = candidate.text,
                                             .kind = symbolOf(candidate.kind),
                                             .detail = candidate.type,
                                             .documentation = {},
                                             .insertText = {} });
        // The editor sorts by this text, and otherwise by the label.
        item["sortText"] = std::format("{:02}{}", candidate.rank, candidate.text);
        item["textEdit"] = Json { { "range", range }, { "newText", candidate.text } };
        if (!candidate.builtin.empty())
            item["data"] = Json { { "builtin", candidate.builtin } };
        result.push_back(std::move(item));
    }
    return result;
}

Json StrictLspServer::resolveCompletion(Json const& params)
{
    auto item = params;
    auto const builtin = params.value(Json::json_pointer { "/data/builtin" }, std::string {});
    auto const& documentation = ide::documentationOfBuiltin(builtin);
    auto const text = ide::toMarkdown(
        { .range = {}, .signature = {}, .effects = documentation.effects, .text = documentation.text });
    if (!text.empty())
        item["documentation"] = MarkupContent { .value = text };
    return item;
}

// }}}

} // namespace endo::lsp
