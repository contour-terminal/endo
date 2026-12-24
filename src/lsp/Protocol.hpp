// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <lsp/LspTypes.hpp>

#include <span>
#include <string>

#include <frontend/Diagnostic.hpp>
#include <frontend/SourcePosition.hpp>
#include <ide/Outline.hpp>
#include <nlohmann/json.hpp>

/// Converts between what the language server knows and what the protocol says.
namespace endo::lsp
{

/// @return A place as the protocol counts it.
[[nodiscard]] Position toProtocol(frontend::SourceLines const& lines, frontend::SourcePosition position);

/// @return A range as the protocol counts it.
[[nodiscard]] Range toProtocol(frontend::SourceLines const& lines, frontend::SourceRange const& range);

/// @return Changes as the protocol has them.
[[nodiscard]] nlohmann::json toProtocol(frontend::SourceLines const& lines,
                                        std::span<frontend::TextEdit const> edits);

/// @return A place of the protocol in a text.
[[nodiscard]] frontend::SourcePosition fromProtocol(frontend::SourceLines const& lines,
                                                    Position const& position);

/// @return A range of the protocol in a text.
[[nodiscard]] frontend::SourceRange fromProtocol(frontend::SourceLines const& lines, Range const& range);

/// @param params The parameters of a request about a place.
/// @return The place.
[[nodiscard]] frontend::SourcePosition positionIn(nlohmann::json const& params,
                                                  frontend::SourceLines const& lines);

/// @param params The parameters of a request about a document.
/// @return Its URI.
[[nodiscard]] std::string uriIn(nlohmann::json const& params);

/// @return What the editor shows for an entry of an outline.
[[nodiscard]] SymbolKind symbolKindOf(ide::OutlineKind kind);

} // namespace endo::lsp
