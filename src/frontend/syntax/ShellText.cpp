// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/Utf8.hpp>
#include <frontend/syntax/CommandWord.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/ShellText.hpp>
#include <frontend/syntax/StringEscape.hpp>
#include <frontend/syntax/Table.hpp>
#include <frontend/syntax/TokenCursor.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// The characters that end a word in a shell, unless they are quoted.
    constexpr auto WordEnds = std::string_view { " \t\n|&;<>()" };

    /// The characters besides letters and digits that a word can have without quotes, wherever they stand.
    constexpr auto PlainCharacters = std::string_view { "_-.+:=@%^" };

    [[nodiscard]] bool isLetterOrDigit(char character) noexcept
    {
        return isLetter(character) || isDigit(character);
    }

    /// Takes the first characters off a text.
    [[nodiscard]] std::string_view takeFrom(std::string_view& text, std::size_t count) noexcept
    {
        auto const taken = text.substr(0, count);
        text.remove_prefix(taken.size());
        return taken;
    }

    /// Takes `$NAME` or `${NAME}` off a text that starts with a `$`.
    /// @return The name, or nothing if something else stands there.
    [[nodiscard]] std::optional<std::string_view> takeVariable(std::string_view& text)
    {
        auto const isInBraces = text.starts_with("${");
        auto const rest = text.substr(isInBraces ? 2 : 1);
        auto const isPart = [](char character) {
            return isLetterOrDigit(character) || character == '_';
        };
        auto const name = rest.substr(
            0, static_cast<std::size_t>(std::ranges::distance(rest | std::views::take_while(isPart))));
        if (!isVariableName(name) || (isInBraces && !rest.substr(name.size()).starts_with('}')))
            return std::nullopt;
        text.remove_prefix(name.size() + (isInBraces ? 3 : 1));
        return name;
    }

    /// @return Whether a text means the same without quotes, also next to other parts of a word.
    [[nodiscard]] bool isPlain(std::string_view text) noexcept
    {
        // Three dots at the start of an argument are a list of them.
        return !text.starts_with("...") && std::ranges::all_of(text, [](char character) {
            return isLetterOrDigit(character) || PlainCharacters.contains(character);
        });
    }

    /// @return Whether a user can have this name.
    [[nodiscard]] bool isUserName(std::string_view text) noexcept
    {
        return !text.empty() && !isDigit(text.front()) && !std::string_view { "-.+" }.contains(text.front())
               && std::ranges::all_of(text, [](char character) {
                      return isLetterOrDigit(character) || std::string_view { "_-." }.contains(character);
                  });
    }

    /// @param rest A source.
    /// @return Whether the last character of the line is next, and it is a backslash.
    [[nodiscard]] bool isContinuation(std::string_view rest) noexcept
    {
        return rest == "\\";
    }

    /// Brackets in a word as a shell reads them.
    struct ShellBrackets
    {
        bool isPattern = false; ///< Whether they stand for several words. Else they are text.
        bool hasEscape = false; ///< Whether a backslash stands in them.
    };

    /// @param source The source from a `{` or `[` on.
    /// @return The brackets, or nothing if they are not closed in the same word, or have quotes or other
    ///         braces in them.
    [[nodiscard]] std::optional<ShellBrackets> bracketsAt(std::string_view source) noexcept
    {
        auto const isSet = source.starts_with('[');
        auto result = ShellBrackets { .isPattern = isSet };
        auto isEscaped = false;
        for (auto const index: std::views::iota(std::size_t { 1 }, source.size()))
        {
            auto const rest = source.substr(index);
            if (std::exchange(isEscaped, false))
                continue;
            if (rest.front() == (isSet ? ']' : '}') && !(isSet && isFirstInSet(source, index)))
                return result;
            if (WordEnds.contains(rest.front()) || std::string_view { "\"'`{" }.contains(rest.front()))
                return std::nullopt;
            isEscaped = rest.front() == '\\';
            result.hasEscape = result.hasEscape || isEscaped;
            result.isPattern = result.isPattern || rest.front() == ',' || rest.starts_with("..");
        }
        return std::nullopt;
    }

    /// Reads a word as a shell does.
    class ShellWordReader
    {
      public:
        /// @param source The source from the start of the word on, up to the end of the line.
        /// @param context How to read it.
        ShellWordReader(std::string_view source, ShellWordContext const& context):
            _context { context },
            _source { source },
            _rest { source.substr(0, MaxRepeatedCode + 1) },
            _isAssignment { context.role == ShellWordRole::Value }
        {
        }

        /// @return The word, or nothing if it is not certain what it is.
        [[nodiscard]] std::optional<ShellWord> read() &&
        {
            while (!isAtEnd())
                if (!readPiece())
                    return std::nullopt;
            // A parenthesis that touches it would become a part of the argument.
            if (position() > MaxRepeatedCode || _rest.starts_with('('))
                return std::nullopt;
            _word.role = _context.role;
            _word.length = position();
            _word.isContinued = isContinuation(_source.substr(position()));
            return std::move(_word);
        }

      private:
        /// How a part of a word is read that starts with a special character.
        struct PieceRule
        {
            char start = '\0';                         ///< The character.
            bool (ShellWordReader::*read)() = nullptr; ///< Reads the part. Returns whether it is known.
        };

        [[nodiscard]] std::size_t position() const noexcept
        {
            return std::min(_source.size(), MaxRepeatedCode + 1) - _rest.size();
        }

        [[nodiscard]] bool isAtEnd() const noexcept
        {
            return _rest.empty() || endsWord(_source.substr(position()), _context);
        }

        [[nodiscard]] bool readPiece()
        {
            constexpr auto Rules = std::array {
                PieceRule { .start = '\\', .read = &ShellWordReader::readEscape },
                PieceRule { .start = '\'', .read = &ShellWordReader::readSingleQuoted },
                PieceRule { .start = '"', .read = &ShellWordReader::readDoubleQuoted },
                PieceRule { .start = '$', .read = &ShellWordReader::readVariable },
                PieceRule { .start = '`', .read = &ShellWordReader::readUnknown },
                PieceRule { .start = '~', .read = &ShellWordReader::readTilde },
                PieceRule { .start = '*', .read = &ShellWordReader::readWildcard },
                PieceRule { .start = '?', .read = &ShellWordReader::readWildcard },
                PieceRule { .start = '[', .read = &ShellWordReader::readClass },
                PieceRule { .start = '{', .read = &ShellWordReader::readBraces },
            };
            auto const* const rule = findRow(Rules, _rest.front(), &PieceRule::start);
            // Before the part is read, since a `~` asks for it.
            auto const canBeHome = std::exchange(_canBeHome, false);
            if (rule == nullptr)
                return readCharacter();
            if (rule->start == '~' && !canBeHome)
                return add(ShellPieceKind::Text, takeFrom(_rest, 1));
            return (this->*rule->read)();
        }

        /// Adds a part, or its text to the last one.
        bool add(ShellPieceKind kind, std::string_view text)
        {
            if (kind == ShellPieceKind::Text && !_word.pieces.empty()
                && _word.pieces.back().kind == ShellPieceKind::Text)
                _word.pieces.back().text += text;
            else
                _word.pieces.push_back({ .kind = kind, .text = std::string { text } });
            return true;
        }

        /// Reads a character without a special meaning. In `NAME=~/a:~/b`, homes follow two of them.
        [[nodiscard]] bool readCharacter()
        {
            auto const character = _rest.front();
            auto name = _source.substr(0, position());
            if (name.ends_with('+'))
                name.remove_suffix(1);
            auto const startsValue = character == '=' && !_isAssignment
                                     && _context.role == ShellWordRole::Argument && isVariableName(name);
            _canBeHome = startsValue || (character == ':' && _isAssignment);
            _isAssignment = _isAssignment || startsValue;
            return add(ShellPieceKind::Text, takeFrom(_rest, 1));
        }

        [[nodiscard]] bool readUnknown() noexcept
        {
            _rest = {};
            return false;
        }

        [[nodiscard]] bool readEscape()
        {
            if (_rest.size() == 1 || isLetterOrDigit(_rest[1]))
                return false;
            _rest.remove_prefix(1);
            return add(ShellPieceKind::Text, takeFrom(_rest, 1));
        }

        [[nodiscard]] bool readSingleQuoted()
        {
            if (_context.apostrophe == Apostrophe::Text)
                return add(ShellPieceKind::Text, takeFrom(_rest, 1));
            auto const end = _rest.find('\'', 1);
            if (end == std::string_view::npos)
                return false;
            return add(ShellPieceKind::Text, takeFrom(_rest, end + 1).substr(1, end - 1));
        }

        [[nodiscard]] bool readDoubleQuoted()
        {
            // In them, a shell only knows these escapes. Others would be an escape in a file, but are none
            // there.
            constexpr auto Escaped = std::string_view { "$`\"\\" };
            _rest.remove_prefix(1);
            add(ShellPieceKind::Text, {});
            while (!_rest.empty() && _rest.front() != '"')
            {
                auto const character = _rest.front();
                if (character == '$')
                {
                    if (!readVariable())
                        return false;
                    continue;
                }
                if (character == '`'
                    || (character == '\\' && (_rest.size() == 1 || !Escaped.contains(_rest[1]))))
                    return false;
                _rest.remove_prefix(character == '\\' ? 1 : 0);
                add(ShellPieceKind::Text, takeFrom(_rest, 1));
            }
            return !takeFrom(_rest, 1).empty();
        }

        [[nodiscard]] bool readVariable()
        {
            auto const name = takeVariable(_rest);
            return name && add(ShellPieceKind::Variable, *name);
        }

        /// Reads `~` or `~user` where it is a home directory.
        [[nodiscard]] bool readTilde()
        {
            auto const isAtStart = position() == 0;
            _rest.remove_prefix(1);
            auto const user = takeFrom(_rest, _rest.find_first_of("/:\\\"'$`*?[]{}~ \t|&;<>()"));
            // With quotes in the name, a `~` is text.
            if (!_rest.empty() && std::string_view { "\\\"'" }.contains(_rest.front()))
                return add(ShellPieceKind::Text, "~") && add(ShellPieceKind::Text, user);
            // Values of a file only know the home of the user who runs it.
            auto const isKnown = user.empty() || (isAtStart && !_isAssignment && isUserName(user));
            auto const isWhole =
                isAtEnd() || _rest.starts_with('/') || (_isAssignment && _rest.starts_with(':'));
            return isKnown && isWhole && add(ShellPieceKind::Home, user);
        }

        [[nodiscard]] bool readWildcard() { return add(ShellPieceKind::Pattern, takeFrom(_rest, 1)); }

        /// Reads `[a-z]`.
        [[nodiscard]] bool readClass()
        {
            auto const end = _rest.find(']');
            auto const inside = _rest.substr(1, end - 1);
            // In `[]…` and `[!]…`, the `]` can belong to the set.
            auto const characters = inside.substr(inside.starts_with('!') ? 1 : 0);
            auto const isKnown = end != std::string_view::npos && !characters.empty() && isPlain(characters);
            return isKnown && add(ShellPieceKind::Pattern, takeFrom(_rest, end + 1));
        }

        /// Reads `{a,b}` or `{1..3}`. Other braces are text.
        [[nodiscard]] bool readBraces()
        {
            if (auto const braces = bracketsAt(_rest); braces && braces->hasEscape)
                return !braces->isPattern && add(ShellPieceKind::Text, takeFrom(_rest, 1));
            auto const end = _rest.find('}');
            if (end == std::string_view::npos)
                return false;
            auto const inside = _rest.substr(1, end - 1);
            auto const isKnown = std::ranges::all_of(inside, [](char character) {
                return isLetterOrDigit(character) || character == ',' || PlainCharacters.contains(character);
            });
            auto const isPattern =
                inside.contains(',')
                || (inside.contains("..") && !inside.starts_with('.') && !inside.ends_with('.'));
            return isKnown
                   && add(isPattern ? ShellPieceKind::Pattern : ShellPieceKind::Text,
                          takeFrom(_rest, end + 1));
        }

        ShellWordContext _context;
        std::string_view _source;
        std::string_view _rest; ///< What has not been read. It ends behind the longest word.
        ShellWord _word;
        bool _isAssignment;     ///< Whether this is in a value, where a home directory can follow a `:`.
        bool _canBeHome = true; ///< Whether a `~` is a home directory here.
    };

    /// @param pieces Texts, variables and homes.
    /// @param origin Where the values of the variables come from.
    /// @return The interpolated string for them.
    [[nodiscard]] std::string interpolated(std::span<ShellPiece const> pieces, VariableOrigin origin)
    {
        auto result = std::string {};
        for (auto const& piece: pieces)
        {
            if (piece.kind == ShellPieceKind::Text)
                result += interpolatedText(piece.text);
            else if (piece.kind == ShellPieceKind::Home)
                result += std::format("{{{}}}", variableExpression("HOME", VariableOrigin::Environment));
            else
                result += std::format("{{{}}}", variableExpression(piece.text, origin));
        }
        return std::format("$\"{}\"", result);
    }

    /// @param text A text next to a home directory or a pattern.
    /// @return It with quotes around the names of files that need them.
    [[nodiscard]] std::string quotedNames(std::string_view text)
    {
        // Outside of quotes, this starts a comment.
        if (text.contains("//"))
            return quotedText(text);
        if (text.empty())
            return {};
        auto result = std::string {};
        for (auto const name: text | std::views::split('/'))
        {
            auto const part = std::string_view { name };
            result += isPlain(part) ? std::string { part } : quotedText(part);
            result += '/';
        }
        result.pop_back();
        return result;
    }

    /// Takes what stands before the next pattern off some parts of a word.
    [[nodiscard]] std::span<ShellPiece const> takeRun(std::span<ShellPiece const>& pieces)
    {
        auto const end = std::ranges::find(pieces, ShellPieceKind::Pattern, &ShellPiece::kind);
        auto const run = pieces.first(static_cast<std::size_t>(end - pieces.begin()));
        pieces = pieces.subspan(run.size());
        return run;
    }

    /// @param run Parts of a word without a pattern.
    /// @param origin Where the values of the variables come from.
    /// @return What files write for them next to a home directory or a pattern.
    [[nodiscard]] std::string writtenRun(std::span<ShellPiece const> run, VariableOrigin origin)
    {
        if (run.empty())
            return {};
        if (run.size() == 1 && run.front().kind == ShellPieceKind::Text)
            return quotedNames(run.front().text);
        return interpolated(run, origin);
    }
} // namespace

std::string bindInFileHint(std::span<std::string_view const> words)
{
    auto const isRemoving = words.size() == 2 && (words[0] == "-r" || words[0] == "--remove");
    if (isRemoving && !words[1].contains('"'))
        return std::format(R"(write (Shell.unbind "{}")? in init.endo)", shownCode(words[1]));
    if (words.size() == 1 && words[0] == "--reset")
        return "write (Shell.resetBindings ())? in init.endo";
    if (words.empty() || words[0].starts_with('-'))
        return "files can only change bindings, with Shell.bind and Shell.unbind in init.endo";
    if (words.size() == 2 && !words[0].contains('"') && !words[1].contains('"'))
        return std::format(
            R"(write (Shell.bind "{}" "{}")? in init.endo)", shownCode(words[0]), shownCode(words[1]));
    return R"(write (Shell.bind "ctrl+t" "transpose")? in init.endo)";
}

bool isCode(std::string code)
{
    auto diagnostics = Diagnostics { {} };
    static_cast<void>(parse(std::move(code), {}, diagnostics));
    return !diagnostics.hasErrors();
}

bool endsWord(std::string_view rest, ShellWordContext const& context) noexcept
{
    auto const isEnd = [&](std::string_view text) {
        return text.empty() || WordEnds.contains(text.front())
               || (context.closer != '\0' && text.front() == context.closer) || isContinuation(text);
    };
    return isEnd(rest)
           || (context.lastComma == LastComma::Separator && rest.starts_with(',') && isEnd(rest.substr(1)));
}

bool hasEscapeInPattern(std::string_view source) noexcept
{
    auto isEscaped = false;
    for (auto const index: std::views::iota(std::size_t { 0 }, source.size()))
    {
        auto const character = source[index];
        if (std::exchange(isEscaped, false))
            continue;
        if (WordEnds.contains(character) || std::string_view { "\"'`" }.contains(character))
            return false;
        if (character == '{' || character == '[')
            if (auto const brackets = bracketsAt(source.substr(index)))
                if (brackets->isPattern && brackets->hasEscape)
                    return true;
        isEscaped = character == '\\';
    }
    return false;
}

std::string quotedText(std::string_view text)
{
    auto const escaped = escapedText(text);
    if (escaped == text || text.contains('\'') || hasHidden(text))
        return std::format("\"{}\"", escaped);
    return std::format("'{}'", text);
}

std::optional<DollarString> readDollarString(std::string_view source)
{
    constexpr auto Start = std::string_view { "$'" };
    if (!source.starts_with(Start))
        return std::nullopt;
    auto rest = source.substr(0, MaxRepeatedCode);
    auto const longest = rest.size();
    rest.remove_prefix(Start.size());
    auto result = std::string {};
    while (!rest.empty() && rest.front() != '\'')
    {
        if (rest.front() != '\\')
        {
            result += takeFrom(rest, 1);
            continue;
        }
        auto const written = rest.substr(1, 1);
        auto const* const escape =
            written.empty() ? nullptr : findRow(StringEscapes, written.front(), &StringEscape::written);
        // In a shell, `\$` and a backslash before a backtick are two characters.
        if (written != "'" && (escape == nullptr || std::string_view { "$`" }.contains(written)))
            return std::nullopt;
        result += escape != nullptr ? escape->is : written;
        rest.remove_prefix(2);
    }
    if (rest.empty())
        return std::nullopt;
    return DollarString { .text = std::move(result), .length = longest - rest.size() + 1 };
}

bool canBeInFile(std::string_view name) noexcept
{
    auto const* const word = findWord(name);
    return name != "_" && (word == nullptr || word->role == WordRole::Contextual);
}

std::string variableExpression(std::string_view name, VariableOrigin origin)
{
    auto const shown = shownCode(name);
    // Not `?| ""`: with DIR not set, `rm -rf $DIR/x` would delete `/x`.
    return origin == VariableOrigin::File ? std::string { shown }
                                          : std::format(R"(env "{}" ?| "default")", shown);
}

std::string likelyExpression(std::string_view name)
{
    // `USER` is hardly a value of the file.
    auto const isUpper =
        name.size() > 1
        && std::ranges::none_of(name, [](char letter) { return letter >= 'a' && letter <= 'z'; });
    return variableExpression(
        name, canBeInFile(name) && !isUpper ? VariableOrigin::File : VariableOrigin::Environment);
}

std::string originHint(std::string_view inFile, std::string_view inEnvironment)
{
    if (inFile.empty())
        return std::format("write {} for the environment", inEnvironment);
    return std::format("write {} for a value of this file, or {} for the environment", inFile, inEnvironment);
}

std::optional<ShellWord> readShellWord(std::string_view source, ShellWordContext const& context)
{
    return ShellWordReader { source, context }.read();
}

std::optional<std::string> writtenInFile(ShellWord const& word, VariableOrigin origin)
{
    auto pieces = std::span<ShellPiece const> { word.pieces };
    auto const startsAtHome = !pieces.empty() && pieces.front().kind == ShellPieceKind::Home;
    auto const isOtherUser = startsAtHome && !pieces.front().text.empty();
    auto const hasPattern = std::ranges::contains(pieces, ShellPieceKind::Pattern, &ShellPiece::kind);
    if (word.role != ShellWordRole::Argument && (hasPattern || isOtherUser))
        return std::nullopt;

    auto const isReplaced = [](ShellPiece const& piece) {
        return piece.kind == ShellPieceKind::Variable || piece.kind == ShellPieceKind::Home;
    };
    auto const isInterpolated = word.role == ShellWordRole::Value
                                || std::ranges::any_of(pieces.subspan(startsAtHome ? 1 : 0), isReplaced);
    auto const staysHome = startsAtHome && (!isInterpolated || hasPattern || isOtherUser);
    if (!hasPattern && !staysHome)
    {
        if (isInterpolated)
            return interpolated(pieces, origin);
        return quotedText(pieces.empty() ? std::string_view {} : std::string_view { pieces.front().text });
    }

    // In quotes, `~` and patterns are text, so only what stands between them is quoted.
    auto result = std::string {};
    auto behindHome = std::vector<ShellPiece> {};
    if (staysHome)
    {
        result = std::format("~{}", pieces.front().text);
        behindHome.assign(pieces.begin() + 1, pieces.end());
        // The slash behind it cannot be quoted either.
        if (!behindHome.empty())
        {
            result += '/';
            behindHome.front().text.erase(0, 1);
            if (behindHome.front().text.empty())
                behindHome.erase(behindHome.begin());
        }
        pieces = behindHome;
    }
    while (!pieces.empty())
    {
        result += writtenRun(takeRun(pieces), origin);
        if (pieces.empty())
            break;
        result += pieces.front().text;
        pieces = pieces.subspan(1);
    }
    return result;
}

std::string hintFor(ShellWord const& word)
{
    auto const inEnvironment = writtenInFile(word, VariableOrigin::Environment);
    if (!inEnvironment)
        return {};
    auto const isVariable = [](ShellPiece const& piece) {
        return piece.kind == ShellPieceKind::Variable;
    };
    if (std::ranges::none_of(word.pieces, isVariable))
        return std::format("write {}", *inEnvironment);
    auto const isInFile = std::ranges::all_of(
        word.pieces, [&](ShellPiece const& piece) { return !isVariable(piece) || canBeInFile(piece.text); });
    return originHint(isInFile ? writtenInFile(word, VariableOrigin::File).value_or("") : "", *inEnvironment);
}

ShellSubstitution readSubstitution(std::string_view source, SubstitutionPlace place)
{
    constexpr auto Unknown = std::string_view { "(& cmd)?" };
    auto const isBacktick = source.starts_with('`');
    auto const ends = std::string_view { place == SubstitutionPlace::Code ? "\n" : "\"\n" };
    auto const whole = source;
    // Only the start matters, and the source can be long.
    source = source.substr(0, MaxRepeatedCode + 3);
    auto const rest = source.substr(0, source.find_first_of(ends)).substr(isBacktick ? 1 : 2);
    auto const command = rest.substr(0, rest.find(isBacktick ? '`' : ')'));
    auto const isClosed = command.size() < std::min(rest.size(), MaxRepeatedCode);
    if (isClosed && command.find_first_not_of(" \t") == std::string_view::npos)
        return {};
    // If there are others in it, this is not where it ends. In `$"…"`, a `{` starts a value there, but would
    // be text in the command.
    auto const special = std::string_view { place == SubstitutionPlace::Interpolated ? "($`{" : "($`" };
    auto expression = std::format("(& {})?", command);
    if (!isClosed || command.find_first_of(special) != std::string_view::npos)
        return { .expression = std::string { Unknown }, .behind = {} };
    return { .expression = isCode(expression) ? std::move(expression) : std::string { Unknown },
             .behind = whole.substr((isBacktick ? 1 : 2) + command.size() + 1) };
}

} // namespace endo::frontend::syntax
