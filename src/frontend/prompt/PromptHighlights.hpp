// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/SourcePosition.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/prompt/PromptView.hpp>
#include <frontend/syntax/PromptLine.hpp>

namespace endo::frontend
{

/// The places of all characters of a text, found in one pass. SourceLines counts from the start of the line
/// each time, which is too slow for the many tokens of a long line.
class PlaceTable
{
  public:
    /// @param source The text. A copy is kept.
    explicit PlaceTable(std::string source);

    /// @return The text.
    [[nodiscard]] std::string const& source() const noexcept { return _source; }

    /// @return The number of bytes in front of a place; at most the size of the text.
    [[nodiscard]] std::size_t offsetOf(SourcePosition position) const noexcept;

    /// @param offset Where a character starts, in bytes, or the size of the text.
    /// @return Its place.
    [[nodiscard]] SourcePosition positionAt(std::size_t offset) const noexcept;

  private:
    std::string _source;
    std::vector<std::size_t> _characters; ///< Where each character starts; ends with the size of the text.
    std::vector<std::size_t> _lines;      ///< The number of characters in front of each line.
};

/// @param lines A line of the prompt.
/// @param tokens Its tokens.
/// @return The comments between them, in order, without the blanks around them.
[[nodiscard]] std::vector<SourceRange> commentsIn(PlaceTable const& lines,
                                                  std::span<syntax::LineToken const> tokens);

/// Finds out how a line is shown, from what the parser and the checks made of it.
///
/// Each token, node and error gives some of its characters a kind. Where several do, the innermost counts,
/// such as a variable in a string. So a part with an error still has the kinds of its tokens.
class PromptHighlighter
{
  public:
    /// @param source The line.
    explicit PromptHighlighter(std::string source);

    /// Adds a part of the line.
    /// @param tokens Its tokens. For the last part, all that are left.
    /// @param typed The part with its names and types; null if there are none.
    void addPart(std::span<syntax::LineToken const> tokens, TypedFile const* typed);

    /// Adds what is wrong: tokens that cannot stand where they are, and names that nobody knows. Something
    /// that only has the wrong type keeps its kind.
    void addErrors(std::span<Diagnostic const> diagnostics);

    /// @return The pieces that have a kind, in order, without overlaps.
    [[nodiscard]] std::vector<Highlight> highlights() const;

  private:
    /// Some characters and their kind.
    struct Mark
    {
        std::size_t start = 0; ///< Where it starts, in bytes.
        std::size_t end = 0;   ///< Where it ends.
        HighlightKind kind {}; ///< How it is shown.
    };

    void add(SourceRange const& range, HighlightKind kind);
    void addName(SourceRange const& range, std::string_view name, HighlightKind kind);
    void addField(SourceRange const& range, std::string_view name, HighlightKind kind);
    [[nodiscard]] std::string_view textOf(SourceRange const& range) const;

    template <typename Node>
    void visit(Node const& node, TypedFile const& typed);
    void inspect(syntax::Expr const& expr, TypedFile const& typed);
    void addPrograms(syntax::Expr const& expr);
    void inspect(syntax::Stmt const& stmt, TypedFile const& typed);
    void inspect(syntax::Pattern const& pattern, TypedFile const& typed);
    void inspect(syntax::TypeExpr const& type, TypedFile const& typed);

    PlaceTable _lines;
    std::vector<syntax::LineToken> _tokens; ///< Those of all parts.
    std::vector<SourceRange> _known;        ///< The names whose meaning is known, and the plain values.
    std::vector<Mark> _marks;               ///< Of those with the same characters, the last one counts.
};

} // namespace endo::frontend
