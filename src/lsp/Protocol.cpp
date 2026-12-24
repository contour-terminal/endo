// SPDX-License-Identifier: Apache-2.0
#include <lsp/Protocol.hpp>

#include <algorithm>
#include <array>
#include <cstdint>

#include <frontend/syntax/Table.hpp>

namespace endo::lsp
{

using namespace frontend;

namespace
{
    /// How an entry of the outline is shown.
    struct OutlineRow
    {
        ide::OutlineKind kind;  ///< The kind.
        lsp::SymbolKind symbol; ///< What the editor shows for it.
    };

    constexpr auto OutlineRows = std::to_array<OutlineRow>({
        { .kind = ide::OutlineKind::Module, .symbol = lsp::SymbolKind::Module },
        { .kind = ide::OutlineKind::Value, .symbol = lsp::SymbolKind::Variable },
        { .kind = ide::OutlineKind::Function, .symbol = lsp::SymbolKind::Function },
        { .kind = ide::OutlineKind::Property, .symbol = lsp::SymbolKind::Property },
        { .kind = ide::OutlineKind::Record, .symbol = lsp::SymbolKind::Struct },
        { .kind = ide::OutlineKind::Union, .symbol = lsp::SymbolKind::Enum },
        { .kind = ide::OutlineKind::Alias, .symbol = lsp::SymbolKind::Class },
        { .kind = ide::OutlineKind::Field, .symbol = lsp::SymbolKind::Field },
        { .kind = ide::OutlineKind::Case, .symbol = lsp::SymbolKind::EnumMember },
    });
} // namespace

Position toProtocol(SourceLines const& lines, SourcePosition position)
{
    auto const place = lines.toUtf16(position);
    return { .line = static_cast<int>(place.line), .character = static_cast<int>(place.character) };
}

Range toProtocol(SourceLines const& lines, SourceRange const& range)
{
    return { .start = toProtocol(lines, startOf(range)), .end = toProtocol(lines, endOf(range)) };
}

nlohmann::json toProtocol(SourceLines const& lines, std::span<frontend::TextEdit const> edits)
{
    auto result = nlohmann::json::array();
    for (auto const& edit: edits)
        result.push_back(lsp::TextEdit { .range = toProtocol(lines, edit.range), .newText = edit.text });
    return result;
}

SourcePosition fromProtocol(SourceLines const& lines, Position const& position)
{
    return lines.fromUtf16({ .line = static_cast<uint32_t>(std::max(position.line, 0)),
                             .character = static_cast<uint32_t>(std::max(position.character, 0)) });
}

SourceRange fromProtocol(SourceLines const& lines, Range const& range)
{
    auto const start = fromProtocol(lines, range.start);
    auto const end = fromProtocol(lines, range.end);
    return { .line = start.line, .column = start.column, .endLine = end.line, .endColumn = end.column };
}

SourcePosition positionIn(nlohmann::json const& params, SourceLines const& lines)
{
    return fromProtocol(lines, params.at("position").get<Position>());
}

std::string uriIn(nlohmann::json const& params)
{
    return params.at("textDocument").at("uri").get<std::string>();
}

lsp::SymbolKind symbolKindOf(ide::OutlineKind kind)
{
    auto const* const row = syntax::findRow(OutlineRows, kind, &OutlineRow::kind);
    return row == nullptr ? lsp::SymbolKind::Variable : row->symbol;
}

} // namespace endo::lsp
