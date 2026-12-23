// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <iterator>
#include <span>
#include <string_view>
#include <utility>

#include <frontend/check/CommandWords.hpp>
#include <frontend/check/RuleWalk.hpp>
#include <frontend/syntax/CommandWord.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend
{

namespace
{
    using syntax::WordPartKind;

    /// How the characters of a text are meant.
    enum class TextKind : uint8_t
    {
        Exact, ///< In quotes: each one stands for itself.
        Bare,  ///< Not in quotes, but without special characters.
        Glob,  ///< It matches names of files.
    };

    struct TextPiece
    {
        TextKind kind {};
        std::string text;
    };

    /// A piece of a word: a text, or the number of a computed part.
    using Piece = std::variant<TextPiece, std::size_t>;
    using Pieces = std::vector<Piece>;

    /// Adds a text, joined with one of the same kind in front of it.
    void addText(Pieces& pieces, TextKind kind, std::string_view text)
    {
        auto* const last = pieces.empty() ? nullptr : std::get_if<TextPiece>(&pieces.back());
        if (last != nullptr && last->kind == kind)
            last->text += text;
        else if (!text.empty())
            pieces.emplace_back(TextPiece { .kind = kind, .text = std::string { text } });
    }

    void addAll(Pieces& pieces, Pieces const& more)
    {
        for (auto const& piece: more)
        {
            if (auto const* const text = std::get_if<TextPiece>(&piece))
                addText(pieces, text->kind, text->text);
            else
                pieces.push_back(piece);
        }
    }

    /// @param text A word from braces, without quotes.
    [[nodiscard]] Pieces piecesOf(std::string_view text)
    {
        auto pieces = Pieces {};
        for (auto const& part: syntax::splitWord(text, {}, syntax::WordPosition::BehindString))
            // Braces that are left are text, such as those of '{a,{b}}'.
            addText(pieces, part.kind == WordPartKind::Glob ? TextKind::Glob : TextKind::Bare, part.text);
        return pieces;
    }

    /// @param text A text of the kind Exact.
    [[nodiscard]] std::string quoted(std::string_view text)
    {
        auto result = std::string {};
        for (auto const character: text)
        {
            if (std::string_view { R"(*?[]\)" }.contains(character))
                result += '\\';
            result += character;
        }
        return result;
    }

    /// Writes a bare text for a pattern. A `[` in it is only a character, so it must not start a set with
    /// what follows. A `\` stays, but only quotes what is written behind it, not what a value or string has.
    /// @param isBeforeGlob Whether a glob follows it.
    [[nodiscard]] std::string bareInPattern(std::string_view text, bool isBeforeGlob)
    {
        auto result = std::string {};
        auto isQuoting = false;
        for (auto const character: text)
        {
            if (character == '[' && !isQuoting)
                result += '\\';
            result += character;
            isQuoting = character == '\\' && !isQuoting;
        }
        if (isQuoting && !isBeforeGlob)
            result += '\\';
        return result;
    }

    /// @param text A glob, as it is written.
    [[nodiscard]] std::string globInPattern(std::string_view text)
    {
        // Shells take both '^' and '!' for "none of these", the tree only '!'.
        return text.starts_with("[^") ? "[!" + std::string { text.substr(2) } : std::string { text };
    }

    [[nodiscard]] ExpandedWord joined(std::span<Piece const> pieces)
    {
        auto const isGlob = [](Piece const& piece) {
            auto const* const text = std::get_if<TextPiece>(&piece);
            return text != nullptr && text->kind == TextKind::Glob;
        };
        auto const isPattern = std::ranges::any_of(pieces, isGlob);
        auto const written = [&](TextPiece const& piece, bool isBeforeGlob) {
            if (!isPattern)
                return piece.text;
            switch (piece.kind)
            {
                case TextKind::Exact: return quoted(piece.text);
                case TextKind::Bare: return bareInPattern(piece.text, isBeforeGlob);
                case TextKind::Glob: break;
            }
            return globInPattern(piece.text);
        };

        auto word =
            ExpandedWord { .use = isPattern ? ArgumentUse::Pattern : ArgumentUse::Text, .fragments = {} };
        while (!pieces.empty())
        {
            auto const& piece = pieces.front();
            pieces = pieces.subspan(1);
            auto const* const text = std::get_if<TextPiece>(&piece);
            if (text == nullptr)
            {
                word.fragments.emplace_back(std::get<std::size_t>(piece));
                continue;
            }
            auto const more = written(*text, !pieces.empty() && isGlob(pieces.front()));
            auto* const last =
                word.fragments.empty() ? nullptr : std::get_if<std::string>(&word.fragments.back());
            if (last != nullptr)
                *last += more;
            else
                word.fragments.emplace_back(more);
        }
        return word;
    }

    /// Expands one word, part by part.
    class Expansion
    {
      public:
        [[nodiscard]] std::expected<void, WordError> add(syntax::WordPart const& part, SourceRange word)
        {
            switch (part.kind)
            {
                case WordPartKind::Text:
                    addToAll({ TextPiece { .kind = TextKind::Bare, .text = part.text } });
                    break;
                case WordPartKind::Glob:
                    addToAll({ TextPiece { .kind = TextKind::Glob, .text = part.text } });
                    break;
                case WordPartKind::Home: addToAll({ compute(HomeOf { part.text }) }); break;
                case WordPartKind::Quoted:
                    if (auto const* const literal = std::get_if<syntax::StringLit>(&part.value->node))
                        addToAll({ TextPiece { .kind = TextKind::Exact, .text = literal->value } });
                    break;
                case WordPartKind::Interpolated:
                    if (auto const* const text = std::get_if<syntax::Interpolation>(&part.value->node))
                        addToAll(piecesOfInterpolation(*text));
                    break;
                case WordPartKind::Braces: return addBraces(part, word);
            }
            return {};
        }

        [[nodiscard]] ExpandedWords finish() &&
        {
            auto result = ExpandedWords { .computed = std::move(_computed), .words = {} };
            result.words.reserve(_words.size());
            for (auto const& word: _words)
                result.words.push_back(joined(word));
            return result;
        }

      private:
        [[nodiscard]] Piece compute(ComputedPart part)
        {
            _computed.push_back(std::move(part));
            return _computed.size() - 1;
        }

        [[nodiscard]] Pieces piecesOfInterpolation(syntax::Interpolation const& text)
        {
            auto pieces = Pieces {};
            for (auto const& part: text.parts)
            {
                if (auto const* const literal = std::get_if<syntax::StringLit>(&part->node))
                    addText(pieces, TextKind::Exact, literal->value);
                else
                    pieces.push_back(compute(part.get()));
            }
            return pieces;
        }

        void addToAll(Pieces const& pieces)
        {
            for (auto& word: _words)
                addAll(word, pieces);
        }

        [[nodiscard]] std::expected<void, WordError> addBraces(syntax::WordPart const& part, SourceRange word)
        {
            auto const ends = expandBraces(part.text);
            auto const tooMany =
                std::unexpected { WordError { .mistake = BraceMistake::TooManyWords, .range = word } };
            if (!ends && ends.error().mistake == BraceMistake::TooManyWords)
                return tooMany;
            if (!ends)
                return std::unexpected { WordError { .mistake = ends.error().mistake,
                                                     .range = placeIn(part, ends.error()) } };
            if (_words.size() * ends->size() > MostWords)
                return tooMany;
            auto all = std::vector<Pieces> {};
            all.reserve(_words.size() * ends->size());
            for (auto const& start: _words)
                for (auto const& end: *ends)
                    addAll(all.emplace_back(start), piecesOf(end));
            _words = std::move(all);
            return {};
        }

        /// @return The place of an error in braces, which stand in one line.
        [[nodiscard]] static SourceRange placeIn(syntax::WordPart const& part, BraceError const& error)
        {
            auto const columns = [](std::string_view text) {
                return static_cast<uint32_t>(std::ranges::count_if(text, [](char character) {
                    return (static_cast<unsigned char>(character) & 0b1100'0000U) != 0b1000'0000U;
                }));
            };
            auto const text = std::string_view { part.text };
            auto range = part.range;
            range.column += columns(text.substr(0, error.offset));
            range.endLine = range.line;
            range.endColumn = range.column + columns(text.substr(error.offset, error.length));
            return range;
        }

        std::vector<ComputedPart> _computed;
        std::vector<Pieces> _words { Pieces {} };
    };

    /// What to say about a mistake.
    struct MistakeText
    {
        BraceMistake mistake {};
        std::string_view message;
        std::string_view hint;
    };

    constexpr auto MistakeTexts = std::to_array<MistakeText>({
        { .mistake = BraceMistake::Range,
          .message = "'{a..b}' counts from one integer or letter to another",
          .hint = "write it as in '{1..3}' or '{a..e}', or put it in quotes" },
        { .mistake = BraceMistake::TooManyWords,
          .message = "the braces make more than 10,000 words of this one",
          .hint = "compute a list, and pass it with '...'" },
    });

    /// Looks at the words of all commands.
    class BraceCheck: public RuleWalk
    {
      public:
        explicit BraceCheck(Diagnostics& diagnostics): _diagnostics { diagnostics } {}

        void found(syntax::Expr const& /*expr*/, syntax::CommandExpr const& command)
        {
            // Braces cannot stand in the name of a program or in a target.
            for (auto const& stage: command.stages)
                if (auto const* const program = std::get_if<syntax::ProgramStage>(&stage))
                    std::ranges::for_each(program->arguments, [&](auto const& argument) { check(argument); });
        }

        [[nodiscard]] bool isCorrect() const noexcept { return _isCorrect; }

      private:
        void check(syntax::CommandArgument const& argument)
        {
            if (!std::ranges::contains(argument.parts, WordPartKind::Braces, &syntax::WordPart::kind))
                return;
            auto const words = expandWord(argument);
            if (words)
                return;
            auto const& text = *syntax::findRow(MistakeTexts, words.error().mistake, &MistakeText::mistake);
            _diagnostics.error(words.error().range, std::string { text.message }, std::string { text.hint });
            _isCorrect = false;
        }

        Diagnostics& _diagnostics;
        bool _isCorrect = true;
    };
} // namespace

std::expected<ExpandedWords, WordError> expandWord(syntax::CommandArgument const& word)
{
    auto expansion = Expansion {};
    for (auto const& part: word.parts)
        if (auto const added = expansion.add(part, word.range); !added)
            return std::unexpected { added.error() };
    return std::move(expansion).finish();
}

bool areBracesCorrect(syntax::File const& file, Diagnostics& diagnostics)
{
    auto check = BraceCheck { diagnostics };
    check.visitAll(file);
    return check.isCorrect();
}

} // namespace endo::frontend
