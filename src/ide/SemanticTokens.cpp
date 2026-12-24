// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <ranges>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <variant>

#include <frontend/Utf8.hpp>
#include <frontend/syntax/Table.hpp>
#include <frontend/syntax/TokenCursor.hpp>
#include <ide/Occurrences.hpp>
#include <ide/SemanticTokens.hpp>

namespace endo::ide
{

using namespace frontend;

namespace
{
    /// How the names of a kind of symbol are shown.
    struct SymbolRow
    {
        SymbolKind symbol;  ///< The kind of symbol.
        SemanticKind shown; ///< How it is shown.
    };

    constexpr auto SymbolRows = std::to_array<SymbolRow>({
        { .symbol = SymbolKind::Local, .shown = SemanticKind::Variable },
        { .symbol = SymbolKind::Value, .shown = SemanticKind::Variable },
        { .symbol = SymbolKind::Function, .shown = SemanticKind::Function },
        { .symbol = SymbolKind::Property, .shown = SemanticKind::Property },
        { .symbol = SymbolKind::Type, .shown = SemanticKind::Type },
        { .symbol = SymbolKind::Case, .shown = SemanticKind::EnumMember },
        { .symbol = SymbolKind::Field, .shown = SemanticKind::Property },
        { .symbol = SymbolKind::Module, .shown = SemanticKind::Namespace },
        { .symbol = SymbolKind::Condition, .shown = SemanticKind::Variable },
    });

    /// Gives each character of a source a kind. What comes later covers what was there.
    class Painter
    {
      public:
        explicit Painter(Analysis const& analysis): _analysis { analysis }
        {
            auto const last = analysis.lines().positionAt(analysis.lines().source().size()).line;
            for (auto const line: std::views::iota(uint32_t { 1 }, last + 1))
                _lines.emplace_back(columnsOf(analysis.lines().line(line)));
        }

        [[nodiscard]] std::vector<SemanticToken> run() &&
        {
            for (auto const& statement: _analysis.tree().statements)
                paintBelow(*statement);
            for (auto const& comment: _analysis.tree().comments)
                paint(comment.range, SemanticKind::Comment);
            for (auto const& name: _analysis.names())
                paintName(name);
            for (auto const line: std::views::iota(uint32_t { 1 }, static_cast<uint32_t>(_lines.size()) + 1))
                paintWords(line);
            return tokens();
        }

      private:
        /// What a character belongs to.
        struct Paint
        {
            SemanticKind kind {};
            SemanticModifier modifiers {};
            std::size_t part = 0; ///< Tells it apart from others of the kind that touch it.
            bool operator==(Paint const&) const = default;
        };

        using Cell = std::optional<Paint>;

        // {{{ Painting

        void fill(SourceRange const& range, Cell const& cell)
        {
            auto const lastLine = std::min(range.endLine, static_cast<uint32_t>(_lines.size()));
            for (auto const line: std::views::iota(range.line, std::max(range.line, lastLine + 1)))
            {
                auto cells = std::span { _lines[line - 1] };
                auto const start =
                    line == range.line ? std::min<std::size_t>(range.column - 1, cells.size()) : 0;
                auto const end = line == range.endLine
                                     ? std::min<std::size_t>(range.endColumn - 1, cells.size())
                                     : cells.size();
                std::ranges::fill(cells.subspan(start, std::max(start, end) - start), cell);
            }
        }

        void paint(SourceRange const& range,
                   SemanticKind kind,
                   SemanticModifier modifiers = SemanticModifier::None)
        {
            fill(range, Paint { .kind = kind, .modifiers = modifiers, .part = ++_parts });
        }

        void paintName(NameAt const& name)
        {
            auto const& symbol = *name.symbol;
            auto const* const row = syntax::findRow(SymbolRows, symbol.kind, &SymbolRow::symbol);
            if (row == nullptr || !isWritten(symbol.name))
                return;
            auto modifiers = SemanticModifier::None;
            if (name.role == NameRole::Definition)
                modifiers = modifiers | SemanticModifier::Declaration;
            if (name.node && _assigned.contains(*name.node))
                modifiers = modifiers | SemanticModifier::Modification;
            if (!symbol.definition && symbol.kind != SymbolKind::Local)
                modifiers = modifiers | SemanticModifier::BuiltIn;
            paint(name.range, row->shown, modifiers);
        }

        // }}}
        // {{{ The tree

        template <typename Node>
        void paintBelow(Node const& node)
        {
            std::visit([&](auto const& part) { enter(node.range, part); }, node.node);
            syntax::forEachChild(node, [&](auto const& child) { paintBelow(child); });
        }

        void enter(SourceRange const& range, syntax::StringLit const& /*literal*/)
        {
            // The text between two values in a string has been painted with that.
            auto const& cells = _lines[range.line - 1];
            auto const isPainted = range.column <= cells.size() && cells[range.column - 1];
            if (!isPainted)
                paint(range, SemanticKind::String);
        }

        void enter(SourceRange const& range, syntax::NumberLit const& /*literal*/)
        {
            paint(range, SemanticKind::Number);
        }

        void enter(SourceRange const& range, syntax::Interpolation const& interpolation)
        {
            paint(range, SemanticKind::String);
            for (auto const& part: interpolation.parts)
                if (!std::holds_alternative<syntax::StringLit>(part->node))
                    fill(part->range, {});
        }

        void enter(SourceRange const& /*range*/, syntax::CommandExpr const& command)
        {
            for (auto const& stage: command.stages)
            {
                auto const* const program = std::get_if<syntax::ProgramStage>(&stage);
                if (program == nullptr)
                    continue;
                paintWord(program->program, SemanticKind::Function);
                for (auto const& argument: program->arguments)
                    paintWord(argument, SemanticKind::String);
                for (auto const& redirect: program->redirects)
                    if (redirect.target)
                        paintWord(*redirect.target, SemanticKind::String);
            }
        }

        void enter(SourceRange const& /*range*/, syntax::Binary const& binary)
        {
            if (binary.op == syntax::BinaryOp::Assign)
                _assigned.insert(binary.left->id);
        }

        template <typename Part>
        void enter(SourceRange const& /*range*/, Part const& /*part*/)
        {
        }

        void paintWord(syntax::CommandArgument const& word, SemanticKind kind)
        {
            paint(word.range, kind);
            syntax::forEachChild(word, [this](syntax::Expr const& expr) { fill(expr.range, {}); });
        }

        // }}}
        // {{{ Words and signs

        /// @return The kind of a word that is part of nothing else.
        [[nodiscard]] static std::optional<SemanticKind> kindOfWord(std::string_view word)
        {
            return syntax::findWord(word) == nullptr ? std::nullopt : std::optional { SemanticKind::Keyword };
        }

        /// @return The kind of some signs that are part of nothing else.
        [[nodiscard]] static std::optional<SemanticKind> kindOfSigns(std::string_view signs)
        {
            return signs == ":" || signs == "." ? std::nullopt : std::optional { SemanticKind::Operator };
        }

        /// Paints the words and signs of a line that nothing has covered.
        void paintWords(uint32_t line)
        {
            constexpr auto Signs = std::u32string_view { U"|><=:@&?!*+-/%." };
            auto const text = _analysis.lines().line(line);
            auto offset = std::size_t { 0 };
            auto column = uint32_t { 1 };
            // Takes the characters of a kind, starting at the current one.
            auto const take = [&](auto const& belongs) {
                auto const start = offset;
                while (offset < text.size() && !_lines[line - 1][column - 1])
                {
                    auto const character = firstCharacterOf(text.substr(offset));
                    if (!belongs(character.value))
                        break;
                    offset += character.length;
                    ++column;
                }
                return text.substr(start, offset - start);
            };
            auto const isSign = [&](char32_t character) {
                return Signs.contains(character);
            };
            while (offset < text.size())
            {
                auto const start = column;
                // A `-` can be a part of a name, but no name starts with it.
                auto const signs = take(isSign);
                auto const word = signs.empty() ? take(syntax::isNameCharacter) : signs;
                if (word.empty())
                {
                    offset += firstCharacterOf(text.substr(offset)).length;
                    ++column;
                    continue;
                }
                if (auto const kind = signs.empty() ? kindOfWord(word) : kindOfSigns(word))
                    paint({ .line = line, .column = start, .endLine = line, .endColumn = column }, *kind);
            }
        }

        // }}}

        /// @return The runs of characters that belong together.
        [[nodiscard]] std::vector<SemanticToken> tokens() const
        {
            auto result = std::vector<SemanticToken> {};
            for (auto const& [index, cells]: std::views::zip(std::views::iota(uint32_t { 1 }), _lines))
            {
                auto column = uint32_t { 1 };
                for (auto const& run: cells | std::views::chunk_by(std::equal_to {}))
                {
                    auto const end = column + static_cast<uint32_t>(std::ranges::distance(run));
                    if (auto const& cell = *run.begin())
                        result.push_back({ .range = { .line = index,
                                                      .column = column,
                                                      .endLine = index,
                                                      .endColumn = end },
                                           .kind = cell->kind,
                                           .modifiers = cell->modifiers });
                    column = end;
                }
            }
            return result;
        }

        Analysis const& _analysis;
        std::vector<std::vector<Cell>> _lines;        ///< The characters of each line.
        std::unordered_set<syntax::NodeId> _assigned; ///< What stands in front of a `<-`.
        std::size_t _parts = 0;                       ///< The number of parts so far.
    };
} // namespace

std::vector<SemanticToken> semanticTokensOf(Analysis const& analysis)
{
    return Painter { analysis }.run();
}

} // namespace endo::ide
