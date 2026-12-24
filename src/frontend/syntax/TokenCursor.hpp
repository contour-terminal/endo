// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/Utf8.hpp>
#include <frontend/syntax/CommandWord.hpp>
#include <frontend/syntax/Dialect.hpp>
#include <frontend/syntax/HereDocument.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <lexer/Lexer.hpp>

namespace endo::frontend::syntax
{

/// The words with a meaning of their own in the grammar.
enum class Word : uint8_t
{
    None, ///< Any other word, or no word at all.
    And,
    As,
    Assert,
    Assume,
    Because,
    Break,
    Continue,
    Decreases,
    Do,
    Elif,
    Else,
    Ensures,
    Export,
    False,
    Finally,
    For,
    Fun,
    Get,
    Global,
    If,
    Import,
    In,
    Invariant,
    Lazy,
    Let,
    Manual,
    Match,
    Module,
    Mut,
    Mutable,
    Of,
    Open,
    Passthrough,
    Private,
    Rec,
    Requires,
    Return,
    Seq,
    Set,
    Then,
    True,
    Try,
    Type,
    Unreachable,
    Use,
    Uses,
    When,
    Where,
    While,
    With,
    Yield,
};

/// What a word is to the grammar.
enum class WordRole : uint8_t
{
    Keyword,      ///< It is never a name, except for a field.
    Continuation, ///< The same, and it only stands inside of a construct, like `else`.
    Contextual,   ///< It is a name unless the grammar looks for it.
};

/// A row of the table of words.
struct WordInfo
{
    std::string_view text; ///< How it is written.
    Word word;             ///< Which one it is.
    WordRole role;         ///< What it is to the grammar.
};

/// @param text A word as written.
/// @return Its row in the table of words, or null if it is an ordinary name.
[[nodiscard]] WordInfo const* findWord(std::string_view text) noexcept;

/// @param character A character.
/// @return Whether it can be part of a name. The lexer lets more through.
[[nodiscard]] constexpr bool isNameCharacter(char32_t character) noexcept
{
    constexpr auto FirstBehindNoBreakSpace = char32_t { 0xA1 };
    return (character >= U'a' && character <= U'z') || (character >= U'A' && character <= U'Z')
           || (character >= U'0' && character <= U'9') || character == U'_' || character == U'-'
           || (character >= FirstBehindNoBreakSpace && character != ReplacementCharacter
               && lookOf(character) == CharacterLook::Ordinary);
}

/// @param name A name.
/// @return Whether it starts with a capital letter, as those of modules and of the cases of unions do.
[[nodiscard]] constexpr bool isCapitalized(std::string_view name) noexcept
{
    return !name.empty() && name.front() >= 'A' && name.front() <= 'Z';
}

/// @param text A word of a program.
/// @return Whether it can be a name as a whole.
[[nodiscard]] bool isNameText(std::string_view text) noexcept;

/// The `//` of a comment that something touches, as in `//server/share` and `//*`, or that is only slashes.
/// It could be an argument of a command, and a command must not lose one without a word.
struct PathInComment
{
    SourceRange range;         ///< Where the slashes are.
    uint32_t layoutColumn = 0; ///< The column of its line, as in SyntaxToken::layoutColumn; 0 if a token
                               ///< stands on the line before it.
};

/// A token, with what the layout rules need to know about it.
struct SyntaxToken
{
    Token kind = Token::EndOfInput; ///< What it is. Keywords are Token::Identifier with a `word`.
    Word word = Word::None;         ///< The meaning of the word, if it has one.
    std::string text;               ///< The name, digits or string contents; empty for punctuation.
    std::string_view source;        ///< For a part of a string, the source from its start to the end of
                                    ///< the file. It belongs to the cursor. No meaning elsewhere.
    SourceRange range;              ///< Where it stands.
    uint32_t layoutColumn = 0;      ///< Its column for comparing indentation. A tab reaches the next
                                    ///< stop, and a comment before the first token does not count.
    uint32_t lineColumn = 0;        ///< The layoutColumn of the first token on its line.
    uint32_t lineSerial = 0;        ///< The serial of the first token on its line.
    uint32_t serial = 0;            ///< Counts the tokens of the file.
    uint32_t holeBraces = 0;        ///< How many braces are open behind it in the hole of an interpolated
                                    ///< string, counting that of the hole; 0 outside of holes.
    bool isFirstOnLine = false;     ///< Whether no other token stands before it on its line.
    bool hasSpaceBefore = false;    ///< Whether it does not touch the token before it.
    bool hasTabInIndent = false;    ///< Whether it is the first on its line, behind a tab.
    bool isBareWord = false;        ///< Whether it is a word of a command, see ReadMode::Command.
    std::optional<PathInComment> pathBefore; ///< A path that was read as a comment in front of it.

    /// @return Whether it can be used as a name.
    [[nodiscard]] bool isName() const noexcept;

    /// @return Whether a statement can start with it, also a wrong one. False for what only continues
    ///         something, like `else`, `|>` and `)`.
    [[nodiscard]] bool startsStatement() const noexcept;
};

/// The text between the quotes of a string, as it is written.
struct RawString
{
    std::string text;  ///< The text.
    SourceRange range; ///< Where it stands, without the quotes.
};

/// How the source is divided into tokens.
enum class ReadMode : uint8_t
{
    Expression, ///< As an expression: operators are tokens of their own.
    Command,    ///< As the words of a command. A bare word is a Token::Identifier with the text exactly as it
                ///< is written, up to a blank or a character that means something in a command. It has
                ///< complete pairs of `{}` and `[]` only. At the prompt, a `\` in it can take the meaning of
                ///< such a character or of a line break. All other tokens are those of an expression.
};

/// Reads the tokens of a file, one at a time.
///
/// Line breaks are no tokens; they show in SyntaxToken::isFirstOnLine. The source is read only as far
/// as asked for, so the caller can change how the lexer reads what follows (see lexer()).
class TokenCursor
{
  public:
    /// Reads the first token.
    /// @param source The text of the file.
    /// @param dialect Whose rules it follows. They differ in what starts a comment in a command.
    explicit TokenCursor(std::string source, Dialect dialect = Dialect::File);

    ~TokenCursor() = default;
    TokenCursor(TokenCursor const&) = delete;
    TokenCursor(TokenCursor&&) = delete;
    TokenCursor& operator=(TokenCursor const&) = delete;
    TokenCursor& operator=(TokenCursor&&) = delete;

    /// @return The token to look at.
    [[nodiscard]] SyntaxToken const& current() const noexcept { return _current; }

    /// @return The range of the token before the current one; the start of the file if there is none.
    [[nodiscard]] SourceRange const& previousRange() const noexcept { return _previousRange; }

    /// @return The text of the token before the current one, as it can be shown in a message.
    [[nodiscard]] std::string const& previousText() const noexcept { return _previousText; }

    /// @return The token after the current one. It is read in the mode that is set now.
    [[nodiscard]] SyntaxToken const& next() { return ahead(1); }

    /// @param distance How many tokens to look ahead, at least 1.
    /// @return That token behind the current one. It is read in the mode that is set now.
    [[nodiscard]] SyntaxToken const& ahead(std::size_t distance);

    /// Moves to the next token.
    void advance();

    /// Splits a number that starts with a minus into the minus, which becomes the current token, and
    /// the number.
    void splitMinus();

    /// Splits a token of two characters that contains a bracket of a type, such as `>>` or `<(`. The first
    /// character becomes the current token. Does nothing for other tokens.
    void splitAngle();

    /// Splits a word such as `x=1`, which is no name because of its `=`, in front of that. The name becomes
    /// the current token. Does nothing for other tokens.
    void splitEqual();

    /// Reads the current token again in the mode that is set now, if it is the first on its line and
    /// starts with a `'`. No token behind it must have been read.
    void rereadTick();

    /// Sets how the source behind the current token is read. Tokens that have been read behind it are read
    /// again.
    /// @param mode How to read it.
    void setMode(ReadMode mode);

    /// Reads the current token and all behind it again. It must not be the first token since the last
    /// restart.
    /// @param mode How to read them.
    void reread(ReadMode mode);

    /// Reads the current token, the one behind a command, and all behind it again as an expression. A `\` at
    /// the end of a line in front of it still belongs to the command.
    void endCommand();

    /// Takes a `"…"` of the prompt; the current token is its first quote. A `\` and what follows it does not
    /// end the string, and neither does a `"` in the `$(…)` in it.
    /// @param behind How the token behind the string is read.
    /// @return The text; nothing if the string is not closed, and then nothing is taken.
    [[nodiscard]] std::optional<RawString> takeQuoted(ReadMode behind);

    /// A place between two tokens.
    class Mark;

    /// @return The place in front of the current token.
    [[nodiscard]] Mark mark() const;

    /// Goes back to a place.
    /// @param mark The place. The token behind it becomes the current one.
    void returnTo(Mark const& mark);

    /// Goes to a place inside of a text that has been taken, and reads a token there as in a command.
    /// @param place Where the token starts.
    void jumpInto(SourceRange const& place);

    /// Finds the lines below the one of the previous token up to the delimiter; lines that an earlier call
    /// took are passed over. With TabHandling::Remove, the tabs in front of them leave the source. The
    /// current token is read again. The lines stay in the source until dropHereDocument(), so that what
    /// stands in them can be read.
    /// @param delimiter The word on a line of its own that ends the text.
    /// @return Their text, as it stands in the source, with all line breaks as line feeds; nothing if the
    ///         delimiter does not come, and then nothing is taken.
    [[nodiscard]] std::optional<RawString> takeHereDocument(HereDelimiter const& delimiter);

    /// Takes the lines of the last takeHereDocument() out of the source: they are empty lines from then on.
    /// The current token is read again.
    void dropHereDocument();

    /// @return The source in front of a place.
    [[nodiscard]] std::string_view sourceBefore(SourceRange const& place) const noexcept;

    /// @return The source from a place on, up to its end.
    [[nodiscard]] std::string_view sourceBehind(SourceRange const& place) const noexcept;

    /// @return The source below the line of code of a place, behind the lines that here-documents took.
    [[nodiscard]] std::string_view textBelow(SourceRange const& place) const noexcept;

    /// @return The lines that here-documents took.
    [[nodiscard]] std::vector<HereLines> const& hereLines() const noexcept { return _taken; }

    /// Says which lines here-documents of parts in front took.
    /// @param count How many lines, counted from the start of the source.
    void skipLines(std::size_t count) noexcept { _takenLines = count; }

    /// Has to be called where a part of a line of the prompt starts, with its first token as the current one.
    /// If the part starts with a path such as `//bin/ls`, which is a comment in an expression, that becomes
    /// the current token.
    void startPart();

    /// @return Whether a path such as `//bin/ls` stands behind the current token of a line of the prompt, a
    /// `&&`
    ///         or `||`. The next token does not tell, since this would be a comment in an expression.
    [[nodiscard]] bool hasPathBehind();

    /// Sets what a `'` starts, for the tokens that have not been read yet; see Lexer::setTickMeaning().
    /// @param meaning The meaning from now on.
    void setTickMeaning(TickMeaning meaning) noexcept;

    /// @return Whether the current token is the first on its line, with nothing but indentation before it.
    ///         If a comment stands there, the lexer cannot start again at the token.
    [[nodiscard]] bool isAtLineStart() const noexcept;

    /// Continues at the next line below the given one that has a token in one of the given columns,
    /// whatever state the lexer is in.
    /// @param line A line, counted from 1.
    /// @param columns The columns, as in SyntaxToken::layoutColumn.
    /// @param lastRead The line up to which the source has been read, at most `line`. The lines behind it are
    ///                 skipped, and only their comments are kept.
    void restartBelow(uint32_t line, std::span<uint32_t const> columns, uint32_t lastRead);

    /// Looks for the next line of a block, from its text only.
    /// @param line A line of the block, counted from 1.
    /// @param column The column of the block, as in SyntaxToken::layoutColumn.
    /// @return The next line below that starts in the column, or else one further left, which ends the block;
    ///         behind the last line if there is neither. Empty lines and comments do not count, also not what
    ///         stands behind a comment on the last of its lines.
    [[nodiscard]] uint32_t nextLineInBlock(uint32_t line, uint32_t column);

    /// @param line A line, counted from 1.
    /// @return Its text without the indentation; empty behind the last line.
    [[nodiscard]] std::string_view textBehindIndentation(uint32_t line) const noexcept;

    /// @return The layoutColumn of a token that starts a line.
    [[nodiscard]] uint32_t columnOfLine(uint32_t line) const noexcept;

    /// @return The start of a comment that is not closed, once the end of the file has been reached.
    [[nodiscard]] std::optional<SourceRange> unclosedComment() const;

    /// @return How the source is read at the moment.
    [[nodiscard]] ReadMode mode() const noexcept { return _mode; }

    /// @param range Where a token stands.
    /// @return The text from its start to the end of the line.
    [[nodiscard]] std::string_view restOfLine(SourceRange const& range) const noexcept;

    /// @return The number of lines of the source.
    [[nodiscard]] std::size_t lineCount() const noexcept { return _lines.size(); }

    /// @param range Where a token stands.
    /// @param endLine A line below it, counted from 1.
    /// @return The text from the start of the token up to that line, with `\n` behind each line.
    [[nodiscard]] std::string textUpTo(SourceRange const& range, uint32_t endLine) const;

    /// Looks for characters that change the direction of the text, up to the end of the current token,
    /// also in strings and comments. Goes on where the last call stopped.
    /// @return The place of the next one, or nothing. Only the first one of each line is found.
    [[nodiscard]] std::optional<SourceRange> nextDirectionChange() noexcept;

    /// @param range Where a token stands.
    /// @return The character it starts with, or -1 at the end of its line.
    [[nodiscard]] char32_t characterAt(SourceRange const& range) const noexcept;

    /// @param range Where a token could stand.
    /// @return Whether a space or the end of the line stands at its start.
    [[nodiscard]] bool isSpaceAt(SourceRange const& range) const noexcept;

    /// @return The comments up to the last token that was read, in order, see File::comments.
    [[nodiscard]] std::vector<Comment> comments();

  private:
    /// A place in the source.
    struct Position
    {
        std::size_t offset; ///< In bytes.
        uint32_t line;      ///< Counted from 1.
        uint32_t column;    ///< Counted from 1, in characters.
    };

    /// What reading a token needs to know about the one before it.
    struct Predecessor
    {
        SourceRange range;            ///< Its range; line 0 after a restart.
        Token kind = Token::LineFeed; ///< What it is.
        uint32_t lineColumn = 0;      ///< The layoutColumn of the first token on its line.
        uint32_t lineSerial = 0;      ///< The serial of that token.
        uint32_t holeBraces = 0;      ///< See SyntaxToken::holeBraces.
    };

    /// A line of the source.
    struct Line
    {
        std::size_t offset;       ///< Where it starts, in bytes.
        uint32_t length;          ///< Its length in characters, without the line break.
        uint32_t directionChange; ///< The column of the first character that changes the direction of
                                  ///< the text; 0 if there is none.
    };

    /// Lines that comments connect: each starts where the one before it ends.
    struct CommentChain
    {
        std::size_t count = 0; ///< The number of comments of the lexer that have been looked at.
        uint32_t line = 0;     ///< The line on which the first comment of the chain starts.
        uint32_t endLine = 0;  ///< The line on which the last one ends.
    };

    [[nodiscard]] static std::string normalized(std::string source);
    [[nodiscard]] static std::vector<Line> linesOf(std::string_view text);
    [[nodiscard]] std::vector<uint32_t> commentEnds() const;
    [[nodiscard]] Lexer lexerAt(std::size_t line) const;
    [[nodiscard]] static Predecessor predecessorOf(SyntaxToken const& token) noexcept;
    void readBehind(Predecessor const& token, ReadMode mode);
    [[nodiscard]] Position const& locate(uint32_t line, uint32_t column) noexcept;
    [[nodiscard]] Position endOfLast() noexcept;
    void moveLexer(Position const& position);
    void startLexer(Position const& position, std::string prefix);
    void joinCodePoints(SyntaxToken& fragment);
    [[nodiscard]] SourceRange rangeOfRead() const noexcept;
    [[nodiscard]] std::optional<Position> behindComment(Position const& start) const noexcept;
    [[nodiscard]] bool canStartPart(Position const& position) const noexcept;
    [[nodiscard]] bool startsComment(Position const& position, ReadMode mode) const noexcept;
    [[nodiscard]] Position skipBlanksAndComments(Position position, ReadMode mode);
    [[nodiscard]] bool isBehindSeparator() const noexcept;
    [[nodiscard]] bool canContinueLine(ReadMode mode) const noexcept;
    [[nodiscard]] Position behindContinuations(Position const& position);
    [[nodiscard]] Position endOfWord(Position position, WordPosition place) const noexcept;
    [[nodiscard]] std::optional<SyntaxToken> readWord();
    void noteComment(SourceRange const& range) noexcept;
    void notePath(SourceRange const& range) noexcept;
    void keepComment(SourceRange const& range, CommentForm form);
    void keepComment(CommentTrivia const& comment);
    void forgetComments(uint32_t line, uint32_t column) noexcept;
    void findSkippedComments(std::size_t first, std::size_t line);
    [[nodiscard]] bool endCommentsAbove(std::size_t line, std::size_t first);
    [[nodiscard]] std::string_view textOf(std::size_t line) const noexcept;
    [[nodiscard]] SourceRange rangeOf(SourceLocationRange const& location) const noexcept;
    [[nodiscard]] SyntaxToken read();
    [[nodiscard]] uint32_t layoutLineOf(SyntaxToken const& token);
    void place(SyntaxToken& token);

    Dialect _dialect;
    std::string _text;
    std::vector<Line> _lines;
    Lexer _lexer;                     ///< Refers to _text.
    std::deque<SyntaxToken> _pending; ///< Tokens that were read but are behind the current one.
    SourceRange _previousRange { .line = 1, .column = 1, .endLine = 1, .endColumn = 1 };
    std::string _previousText;
    Predecessor _previous;                                   ///< The token before the current one.
    Predecessor _last;                                       ///< The last token that was read.
    Position _known { .offset = 0, .line = 1, .column = 1 }; ///< The last place that locate() found.
    uint32_t _serial = 0;                                    ///< The number of tokens read so far.
    SourceRange _partSeparator {};            ///< The token in front of the part of the line. A
                                              ///< `&` can also be the start of a part.
    std::size_t _partStart = 0;               ///< Where the part of the line starts, in bytes.
    ReadMode _mode = ReadMode::Expression;    ///< How the source is read.
    TickMeaning _ticks = TickMeaning::String; ///< What a `'` starts.
    bool _isLexerBehind = false;              ///< Whether the lexer has to be moved before it can read on.
    bool _isTouched = false;                  ///< Whether the token to be read touches the last one.
    CommentChain _comments;      ///< The last comments that were read. A `\` at the end of a line
                                 ///< connects lines like a comment.
    SourceRange _commandEnd {};  ///< Where the last token of the last command stands.
    uint32_t _continuedLine = 0; ///< The line below the last `\` that continued one.
    std::optional<std::pair<std::size_t, std::size_t>> _hereLines; ///< The first and last line to drop.
    std::vector<HereLines> _taken;                                 ///< What here-documents took.
    std::size_t _takenLines = 0;                 ///< The first line that no here-document took.
    std::vector<Comment> _found;                 ///< All comments so far; place and text come at the end.
    std::vector<uint32_t> _commentEnds;          ///< See commentEnds(); empty until it is needed.
    std::optional<PathInComment> _pathInComment; ///< The one in front of the token that is read next.
    std::size_t _inspectedLines = 0;             ///< The lines that nextDirectionChange() is done with.
    bool _isAtStart = true;                      ///< Whether the lexer still has its first token.
    SyntaxToken _current;                        ///< Comes last, because reading it needs the members above.
};

/// Remembers what stood in front of the current token.
class TokenCursor::Mark
{
    friend class TokenCursor;

    Mark(SourceRange previousRange, std::string previousText, Predecessor previous, ReadMode mode):
        _previousRange { previousRange },
        _previousText { std::move(previousText) },
        _previous { previous },
        _mode { mode }
    {
    }

    SourceRange _previousRange;
    std::string _previousText;
    Predecessor _previous;
    ReadMode _mode;
};

/// @param token A token.
/// @return What stands in the source, if it is known, or else a description.
[[nodiscard]] std::string shownText(SyntaxToken const& token);

/// @param token A token.
/// @return How it is named in a message, such as `'then'` or `the end of the file`.
[[nodiscard]] std::string describe(SyntaxToken const& token);

} // namespace endo::frontend::syntax
