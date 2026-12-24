// SPDX-License-Identifier: Apache-2.0
#include <editor-protocol/JsonTransport.hpp>

#include <lsp/Protocol.hpp>
#include <lsp/StrictLspServer.hpp>

#include <core/Utf8Path.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>

#include <format/PartFormatter.hpp>
#include <format/StrictFormatter.hpp>
#include <ide/InlayHints.hpp>
#include <ide/Outline.hpp>
#include <ide/Regions.hpp>
#include <ide/SemanticTokens.hpp>
#include <ide/SignatureHelp.hpp>

/// @file StrictLspEditing.cpp
/// The requests about one document: what it consists of, how it is shown, and how it is written.

namespace endo::lsp
{

using namespace frontend;

namespace
{
    using Json = nlohmann::json;

    // {{{ Tables

    /// The names of the kinds of tokens, in the order of ide::SemanticKind.
    constexpr auto TokenTypes = std::to_array<std::string_view>({ "keyword",
                                                                  "operator",
                                                                  "comment",
                                                                  "string",
                                                                  "number",
                                                                  "variable",
                                                                  "function",
                                                                  "property",
                                                                  "type",
                                                                  "enumMember",
                                                                  "namespace" });

    /// The names of the bits of ide::SemanticModifier, the lowest first.
    constexpr auto TokenModifiers =
        std::to_array<std::string_view>({ "declaration", "modification", "defaultLibrary" });

    /// The names of what can be folded, in the order of ide::FoldKind.
    constexpr auto FoldKinds = std::to_array<std::string_view>({ "region", "comment", "imports" });

    // }}}

    [[nodiscard]] DocumentSymbol symbolOf(SourceLines const& lines, ide::OutlineEntry const& entry)
    {
        return {
            .name = entry.name,
            .detail = entry.type.empty() ? std::nullopt : std::optional { entry.type },
            .kind = symbolKindOf(entry.kind),
            .range = toProtocol(lines, entry.range),
            .selectionRange = toProtocol(lines, entry.nameRange),
            .children = entry.children
                        | std::views::transform([&](auto const& child) { return symbolOf(lines, child); })
                        | std::ranges::to<std::vector>(),
        };
    }

    /// @return The tokens as the protocol has them: five numbers for each, its place seen from the one
    /// before.
    [[nodiscard]] std::vector<int> encoded(SourceLines const& lines,
                                           std::span<ide::SemanticToken const> tokens)
    {
        auto data = std::vector<int> {};
        auto last = Position {};
        for (auto const& token: tokens)
        {
            auto const range = toProtocol(lines, token.range);
            auto const isOnSameLine = range.start.line == last.line;
            data.insert(data.end(),
                        { range.start.line - last.line,
                          range.start.character - (isOnSameLine ? last.character : 0),
                          range.end.character - range.start.character,
                          static_cast<int>(token.kind),
                          static_cast<int>(token.modifiers) });
            last = range.start;
        }
        return data;
    }

    /// @return The one change that makes the new numbers from the old ones; none if they are the same.
    [[nodiscard]] std::vector<SemanticTokensEdit> changesBetween(std::vector<int> const& before,
                                                                 std::vector<int> const& after)
    {
        auto const [oldStart, newStart] = std::ranges::mismatch(before, after);
        if (oldStart == before.end() && newStart == after.end())
            return {};
        auto const oldRest = std::ranges::subrange(oldStart, before.end());
        auto const newRest = std::ranges::subrange(newStart, after.end());
        auto const oldBack = oldRest | std::views::reverse;
        auto const newBack = newRest | std::views::reverse;
        auto const same = std::ranges::distance(newBack.begin(), std::ranges::mismatch(oldBack, newBack).in2);
        return { { .start = static_cast<int>(oldStart - before.begin()),
                   .deleteCount = static_cast<int>(oldRest.size()) - static_cast<int>(same),
                   .data = { newRest.begin(), newRest.end() - same } } };
    }

    [[nodiscard]] Json editsOf(SourceLines const& lines, std::optional<frontend::TextEdit> const& edit)
    {
        return edit ? toProtocol(lines, std::span { &*edit, 1 }) : Json::array();
    }
} // namespace

// {{{ What a document consists of

Json StrictLspServer::documentSymbol(Json const& params)
{
    auto result = Json::array();
    if (auto const* const document = documentOf(params))
        for (auto const& entry: ide::outlineOf(document->analysis))
            result.push_back(symbolOf(document->analysis.lines(), entry));
    return result;
}

Json StrictLspServer::foldingRange(Json const& params)
{
    auto result = Json::array();
    if (auto const* const document = documentOf(params))
        for (auto const& fold: ide::foldsOf(document->analysis))
            result.push_back(Json { { "startLine", fold.firstLine - 1 },
                                    { "endLine", fold.lastLine - 1 },
                                    { "kind", FoldKinds.at(static_cast<std::size_t>(fold.kind)) } });
    return result;
}

Json StrictLspServer::selectionRange(Json const& params)
{
    auto const* const document = documentOf(params);
    auto result = Json::array();
    if (document == nullptr)
        return result;
    auto const& lines = document->analysis.lines();
    for (auto const& position: params.at("positions"))
    {
        auto selection = Json {};
        auto const ranges =
            ide::selectionsAt(document->analysis, fromProtocol(lines, position.get<Position>()));
        for (auto const& range: ranges | std::views::reverse)
        {
            auto inner = Json { { "range", toProtocol(lines, range) } };
            if (!selection.is_null())
                inner["parent"] = std::move(selection);
            selection = std::move(inner);
        }
        result.push_back(std::move(selection));
    }
    return result;
}

// }}}
// {{{ How it is shown

Json StrictLspServer::semanticLegend()
{
    return SemanticTokensLegend { .tokenTypes = { TokenTypes.begin(), TokenTypes.end() },
                                  .tokenModifiers = { TokenModifiers.begin(), TokenModifiers.end() } };
}

std::string StrictLspServer::rememberTokens(std::string const& uri, std::vector<int> data)
{
    auto id = std::to_string(++_tokenAnswers);
    _lastTokens.insert_or_assign(uri, SentTokens { .id = id, .data = std::move(data) });
    return id;
}

Json StrictLspServer::semanticTokens(Json const& params)
{
    auto const* const document = documentOf(params);
    if (document == nullptr)
        return nullptr;
    auto data = encoded(document->analysis.lines(), ide::semanticTokensOf(document->analysis));
    auto id = rememberTokens(uriIn(params), data);
    return SemanticTokens { .resultId = std::move(id), .data = std::move(data) };
}

Json StrictLspServer::semanticTokensDelta(Json const& params)
{
    auto const* const document = documentOf(params);
    if (document == nullptr)
        return nullptr;
    auto const last = _lastTokens.find(uriIn(params));
    if (last == _lastTokens.end() || last->second.id != params.at("previousResultId").get<std::string>())
        return semanticTokens(params);
    auto data = encoded(document->analysis.lines(), ide::semanticTokensOf(document->analysis));
    auto edits = changesBetween(last->second.data, data);
    auto id = rememberTokens(uriIn(params), std::move(data));
    return SemanticTokensDelta { .resultId = std::move(id), .edits = std::move(edits) };
}

Json StrictLspServer::semanticTokensInRange(Json const& params)
{
    auto const* const document = documentOf(params);
    if (document == nullptr)
        return nullptr;
    auto const& lines = document->analysis.lines();
    auto const range = fromProtocol(lines, params.at("range").get<Range>());
    auto const isInside = [&](ide::SemanticToken const& token) {
        return startOf(token.range) < endOf(range) && startOf(range) < endOf(token.range);
    };
    auto const tokens = ide::semanticTokensOf(document->analysis) | std::views::filter(isInside)
                        | std::ranges::to<std::vector>();
    return SemanticTokens { .resultId = {}, .data = encoded(lines, tokens) };
}

Json StrictLspServer::inlayHint(Json const& params)
{
    auto result = Json::array();
    auto const* const document = documentOf(params);
    if (document == nullptr)
        return result;
    auto const& lines = document->analysis.lines();
    auto const range = fromProtocol(lines, params.at("range").get<Range>());
    for (auto const& hint: ide::typeHintsIn(document->analysis, range))
        result.push_back(InlayHint { .position = toProtocol(lines, hint.position),
                                     .label = ": " + hint.type,
                                     .kind = InlayHintKind::Type,
                                     .tooltip = {},
                                     .data = {} });
    return result;
}

// }}}
// {{{ How it is written

Json StrictLspServer::signatureHelp(Json const& params)
{
    auto const* const document = documentOf(params);
    if (document == nullptr)
        return nullptr;
    auto const& lines = document->analysis.lines();
    auto const examine = [&](std::string text) {
        return std::optional { _analyzer.analyze(document->path, std::move(text)) };
    };
    auto const help = ide::signatureHelpAt(lines, positionIn(params, lines), examine);
    // Without a parameter at the place, an editor would show the first one.
    if (!help || !help->active)
        return nullptr;
    auto const label = SourceLines { help->label };
    auto const offsetOf = [&](std::size_t byte) {
        return label.toUtf16(label.positionAt(byte)).character;
    };
    auto parameters = Json::array();
    for (auto const& [start, length]: help->parameters)
        parameters.push_back(
            Json { { "label",
                     _takesLabelOffsets ? Json::array({ offsetOf(start), offsetOf(start + length) })
                                        : Json(help->label.substr(start, length)) } });
    auto signature = Json { { "label", help->label }, { "parameters", std::move(parameters) } };
    if (!help->text.empty())
        signature["documentation"] = MarkupContent { .value = help->text };
    return Json { { "signatures", Json::array({ std::move(signature) }) },
                  { "activeSignature", 0 },
                  { "activeParameter", *help->active } };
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
        editor_protocol::writeMessage(
            _output,
            editor_protocol::makeNotification("window/logMessage",
                                              Json { { "type", 2 }, { "message", result->faults } }));
    auto const whole = Range { .start = { .line = 0, .character = 0 },
                               .end = toProtocol(lines, lines.positionAt(lines.source().size())) };
    return Json::array({ TextEdit { .range = whole, .newText = result->text } });
}

Json StrictLspServer::rangeFormatting(Json const& params)
{
    auto const* const document = documentOf(params);
    if (document == nullptr)
        return Json::array();
    auto const& lines = document->analysis.lines();
    auto const range = fromProtocol(lines, params.at("range").get<Range>());
    // A selection of whole lines ends at the start of the next one.
    auto const endsInFront = range.endColumn == 1 && range.endLine > range.line;
    auto const edit =
        format::formatPart(lines,
                           core::pathToUtf8(document->path),
                           { .first = range.line, .last = endsInFront ? range.endLine - 1 : range.endLine });
    return editsOf(lines, edit.value_or(std::nullopt));
}

Json StrictLspServer::onTypeFormatting(Json const& params)
{
    auto const* const document = documentOf(params);
    if (document == nullptr)
        return Json::array();
    auto const& analysis = document->analysis;
    auto const position = positionIn(params, analysis.lines());
    auto const typed = params.at("ch").get<std::string>();
    auto edit = std::optional<frontend::TextEdit> {};
    if (typed == "\n")
        edit = format::indentNewLine(analysis.lines(), analysis.tree(), position);
    else if (typed == "|")
        edit = format::alignArm(analysis.lines(), position);
    return editsOf(analysis.lines(), edit);
}

// }}}

} // namespace endo::lsp
