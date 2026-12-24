// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <iterator>
#include <ranges>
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

    /// Adds a text, joined with one of the same kind in front of it. Globs stay apart, since each one has a
    /// meaning of its own.
    void addText(Pieces& pieces, TextKind kind, std::string_view text)
    {
        auto* const last = pieces.empty() ? nullptr : std::get_if<TextPiece>(&pieces.back());
        if (last != nullptr && last->kind == kind && kind != TextKind::Glob)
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

    /// @param word A word from braces, without quotes.
    [[nodiscard]] Pieces piecesOf(PiecedWord const& word)
    {
        auto pieces = Pieces {};
        for (auto const& text: word)
            for (auto const& part: syntax::splitWord(text, {}, syntax::WordPosition::BehindString))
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

    /// @return Whether a bare text ends with a `\` that quotes what follows.
    [[nodiscard]] bool endsQuoting(std::string_view text)
    {
        auto const last = text.find_last_not_of('\\');
        auto const count = last == std::string_view::npos ? text.size() : text.size() - last - 1;
        return count % 2 != 0;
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

    /// @return The text of a piece if it is of a kind, or null.
    [[nodiscard]] TextPiece* textOf(Piece& piece, TextKind kind)
    {
        auto* const text = std::get_if<TextPiece>(&piece);
        return text != nullptr && text->kind == kind ? text : nullptr;
    }

    /// @return The text of a piece if it consists of stars, or null.
    [[nodiscard]] TextPiece* starsOf(Piece& piece)
    {
        auto* const glob = textOf(piece, TextKind::Glob);
        return glob != nullptr && glob->text.starts_with('*') ? glob : nullptr;
    }

    /// Writes `[!…]` for `[^…]`. Both mean "none of these", but the tree is only written with the first.
    void rewriteSets(std::span<Piece> pieces)
    {
        auto isQuoted = false;
        for (auto& piece: pieces)
        {
            auto* const glob = textOf(piece, TextKind::Glob);
            if (glob != nullptr && !isQuoted && glob->text.starts_with("[^"))
                glob->text[1] = '!';
            auto const* const bare = textOf(piece, TextKind::Bare);
            isQuoted = bare != nullptr && endsQuoting(bare->text);
        }
    }

    /// Makes sure that a part of the path is only `**` if the source has it in one piece.
    void separateStars(Pieces& pieces)
    {
        // The same as one star, whatever stars it meets.
        static constexpr auto LikeOne = std::string_view { "***" };
        auto result = Pieces {};
        result.reserve(pieces.size());
        // Whether there are only values behind the last stars. All of them can be empty.
        auto isBehindStars = false;
        for (auto& piece: pieces)
        {
            auto const isValue = std::holds_alternative<std::size_t>(piece);
            auto* const stars = starsOf(piece);
            auto* const starsBefore = result.empty() ? nullptr : starsOf(result.back());
            auto const isBehindValue = !result.empty() && std::holds_alternative<std::size_t>(result.back());
            if (stars != nullptr && starsBefore != nullptr)
            {
                if (starsBefore->text != LikeOne)
                    starsBefore->text = "*";
                continue;
            }
            // A value can also end the part of the path, since it can have a slash.
            if (stars != nullptr && isBehindValue && (isBehindStars || stars->text.size() > 1))
                stars->text = LikeOne;
            if (isValue && starsBefore != nullptr && starsBefore->text.size() > 1)
                starsBefore->text = LikeOne;
            isBehindStars = stars != nullptr || (isValue && isBehindStars);
            result.push_back(std::move(piece));
        }
        pieces = std::move(result);
    }

    [[nodiscard]] ExpandedWord joined(Pieces pieces)
    {
        auto const isGlob = [](Piece& piece) {
            return textOf(piece, TextKind::Glob) != nullptr;
        };
        auto const isPattern = std::ranges::any_of(pieces, isGlob);
        if (isPattern)
        {
            rewriteSets(pieces);
            separateStars(pieces);
        }
        auto const written = [&](TextPiece const& piece, bool isBeforeGlob) {
            if (!isPattern || piece.kind == TextKind::Glob)
                return piece.text;
            return piece.kind == TextKind::Exact ? quoted(piece.text)
                                                 : bareInPattern(piece.text, isBeforeGlob);
        };

        auto word =
            ExpandedWord { .use = isPattern ? ArgumentUse::Pattern : ArgumentUse::Text, .fragments = {} };
        for (auto const index: std::views::iota(std::size_t { 0 }, pieces.size()))
        {
            auto const* const text = std::get_if<TextPiece>(&pieces[index]);
            if (text == nullptr)
            {
                word.fragments.emplace_back(std::get<std::size_t>(pieces[index]));
                continue;
            }
            auto const more = written(*text, index + 1 < pieces.size() && isGlob(pieces[index + 1]));
            auto* const last =
                word.fragments.empty() ? nullptr : std::get_if<std::string>(&word.fragments.back());
            if (last != nullptr)
                *last += more;
            else
                word.fragments.emplace_back(more);
        }
        return word;
    }

    /// @param glob A glob, as it is written.
    /// @return Whether it is a set with a class of characters in it, as in `[[:alpha:]_]`.
    [[nodiscard]] bool hasCharacterClass(std::string_view glob)
    {
        auto const start = glob.starts_with('[') ? glob.find("[:", 1) : std::string_view::npos;
        return start != std::string_view::npos && glob.find(":]", start + 2) != std::string_view::npos;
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
                    if (hasCharacterClass(part.text))
                        return std::unexpected { WordError { .fault = WordFault::CharacterClass,
                                                             .range = part.range } };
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
                case WordPartKind::Expansion:
                    // The value is computed, so nothing in it is a pattern or is divided.
                    if (auto const* const text = std::get_if<syntax::Interpolation>(&part.value->node))
                        addToAll(piecesOfInterpolation(*text));
                    else
                        addToAll({ compute(part.value.get()) });
                    break;
                case WordPartKind::Braces: return addBraces(part, word);
            }
            return {};
        }

        [[nodiscard]] ExpandedWords finish() &&
        {
            auto result = ExpandedWords { .computed = std::move(_computed), .words = {} };
            result.words.reserve(_words.size());
            for (auto& word: _words)
                result.words.push_back(joined(std::move(word)));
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
                std::unexpected { WordError { .fault = WordFault::TooManyWords, .range = word } };
            if (!ends && ends.error().mistake == BraceMistake::TooManyWords)
                return tooMany;
            if (!ends)
                return std::unexpected { WordError {
                    .fault = WordFault::Range,
                    .range = placeIn(part, ends.error().offset, ends.error().length) } };
            for (auto const& text: *ends | std::views::join)
                for (auto const& glob: syntax::splitWord(text, {}, syntax::WordPosition::BehindString))
                    if (glob.kind == WordPartKind::Glob && hasCharacterClass(glob.text))
                        return std::unexpected { WordError {
                            .fault = WordFault::CharacterClass,
                            .range = placeIn(part, part.text.find(glob.text), glob.text.size()) } };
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

        /// @return The place of a piece of braces, which stand in one line.
        [[nodiscard]] static SourceRange placeIn(syntax::WordPart const& part,
                                                 std::size_t offset,
                                                 std::size_t length)
        {
            auto const columns = [](std::string_view text) {
                return static_cast<uint32_t>(std::ranges::count_if(text, [](char character) {
                    return (static_cast<unsigned char>(character) & 0b1100'0000U) != 0b1000'0000U;
                }));
            };
            auto const text = std::string_view { part.text };
            auto range = part.range;
            range.column += columns(text.substr(0, offset));
            range.endLine = range.line;
            range.endColumn = range.column + columns(text.substr(offset, length));
            return range;
        }

        std::vector<ComputedPart> _computed;
        std::vector<Pieces> _words { Pieces {} };
    };

    /// What to say about a mistake.
    struct MistakeText
    {
        WordFault fault {};
        std::string_view message;
        std::string_view hint;
    };

    constexpr auto MistakeTexts = std::to_array<MistakeText>({
        { .fault = WordFault::Range,
          .message = "'{a..b}' counts from one integer or letter to another",
          .hint = "write it as in '{1..3}' or '{a..e}', or put it in quotes" },
        { .fault = WordFault::TooManyWords,
          .message = "the braces make more than 10,000 words of this one",
          .hint = "compute a list, and pass it with '...'" },
        { .fault = WordFault::CharacterClass,
          .message = "there are no classes of characters such as '[:alpha:]'",
          .hint = "write a range, as in '[a-zA-Z]' or '[0-9]'" },
    });

    /// Looks at the words of all commands.
    class WordCheck: public RuleWalk
    {
      public:
        explicit WordCheck(Diagnostics& diagnostics): _diagnostics { diagnostics } {}

        void found(syntax::Expr const& /*expr*/, syntax::CommandExpr const& command)
        {
            // Braces and globs cannot stand in the name of a program or in a target.
            for (auto const& stage: command.stages)
                if (auto const* const program = std::get_if<syntax::ProgramStage>(&stage))
                    std::ranges::for_each(program->arguments, [&](auto const& argument) { check(argument); });
        }

        void found(syntax::Expr const& /*expr*/, syntax::WordList const& list)
        {
            std::ranges::for_each(list.words, [&](auto const& argument) { check(argument); });
        }

        [[nodiscard]] bool isCorrect() const noexcept { return _isCorrect; }

      private:
        void check(syntax::CommandArgument const& argument)
        {
            if (argument.kind != syntax::ArgumentKind::Word)
                return;
            auto const words = expandWord(argument);
            if (words)
                return;
            auto const& text = *syntax::findRow(MistakeTexts, words.error().fault, &MistakeText::fault);
            _diagnostics.error(words.error().range, std::string { text.message }, std::string { text.hint });
            _isCorrect = false;
        }

        Diagnostics& _diagnostics;
        bool _isCorrect = true;
    };
} // namespace

bool isData(ExpandedWord const& word) noexcept
{
    return word.use == ArgumentUse::Text && !word.fragments.empty()
           && std::holds_alternative<std::size_t>(word.fragments.front());
}

std::expected<ExpandedWords, WordError> expandWord(syntax::CommandArgument const& word)
{
    auto expansion = Expansion {};
    for (auto const& part: word.parts)
        if (auto const added = expansion.add(part, word.range); !added)
            return std::unexpected { added.error() };
    return std::move(expansion).finish();
}

bool areWordsCorrect(syntax::File const& file, Diagnostics& diagnostics)
{
    auto check = WordCheck { diagnostics };
    check.visitAll(file);
    return check.isCorrect();
}

} // namespace endo::frontend
