// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/syntax/HereDocument.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/PromptStart.hpp>
#include <frontend/syntax/PromptText.hpp>
#include <frontend/syntax/PromptWords.hpp>
#include <frontend/syntax/ShellText.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// The end word of a here-document, as other shells read it.
    struct EndWord
    {
        std::string text;       ///< Without quotes and `\`.
        std::size_t length = 0; ///< The bytes of the word in the source.
        bool isQuoted = false;  ///< Whether it has quotes or a `\`, so that nothing is replaced.
        bool isAllowed = false; ///< Whether the language has this form.
    };

    /// @param rest The source from the word on, up to the end of the line.
    [[nodiscard]] EndWord readEndWord(std::string_view rest)
    {
        constexpr auto Ends = std::string_view { " \t\r\n;|&<>()" };
        auto word = EndWord {};
        while (word.length < rest.size() && !Ends.contains(rest[word.length]))
        {
            auto const character = rest[word.length++];
            auto const isQuote = character == '"' || character == '\'';
            if (!isQuote && character != '\\')
            {
                word.text += character;
                continue;
            }
            word.isQuoted = true;
            auto const inside = rest.substr(word.length);
            auto const size = isQuote ? std::min(inside.find(character), inside.size())
                                      : std::min(inside.size(), std::size_t { 1 });
            word.text += inside.substr(0, size);
            word.length = std::min(word.length + size + (isQuote ? 1 : 0), rest.size());
        }
        auto const written = rest.substr(0, word.length);
        auto const isWhole = written.size() > 2 && (written.front() == '"' || written.front() == '\'')
                             && written.find(written.front(), 1) == written.size() - 1;
        word.isAllowed = !word.text.empty() && !isDigit(word.text.front())
                         && (isWhole || written.find_first_of("\\$`\"'") == std::string_view::npos);
        return word;
    }

    [[nodiscard]] HereDelimiter delimiterOf(EndWord word, TabHandling tabs)
    {
        return { .text = std::move(word.text),
                 .expansion = word.isQuoted ? HereExpansion::Literal : HereExpansion::Expanded,
                 .tabs = tabs };
    }
} // namespace

namespace
{
    /// @return How many bytes a `$(…)` takes that closes in its line; nothing otherwise.
    [[nodiscard]] std::optional<std::size_t> substitutionLength(std::string_view text)
    {
        auto depth = std::size_t { 0 };
        auto quote = '\0';
        for (auto position = std::size_t { 1 }; position < text.size(); ++position)
        {
            auto const character = text[position];
            if (character == '\\' && quote != '\'')
                ++position;
            else if (quote != '\0')
                quote = character == quote ? '\0' : quote;
            else if (character == '"' || character == '\'')
                quote = character;
            else if (character == '(')
                ++depth;
            else if (character == ')' && --depth == 0)
                return position + 1;
        }
        return std::nullopt;
    }

    constexpr auto RestBelowHint =
        std::string_view { "write the rest in a line of its own below the end word" };

    /// What separates one command from the next.
    struct HereSeparator
    {
        std::string_view text;
        std::string_view openHint; ///< What to do if no command follows; empty if none has to.
    };

    // Below the end word it would be too late: a typed line runs as soon as that comes.
    constexpr auto HereSeparators = std::to_array<HereSeparator>({
        { .text = "&&",
          .openHint = "write a command behind it, in front of the text, as in cat <<EOF && echo done" },
        { .text = "||",
          .openHint = "write a command behind it, in front of the text, as in cat <<EOF || echo failed" },
        { .text = "|",
          .openHint = "write a command behind it, in front of the text, as in cat <<EOF | tr a-z A-Z" },
        { .text = ";", .openHint = {} },
        { .text = "&", .openHint = {} },
    });

    /// Walks over the rest of the line of a `<<WORD`.
    class BehindHereWord
    {
      public:
        BehindHereWord(std::string_view rest, WordScope const& scope) noexcept:
            _rest { rest }, _scope { scope }
        {
        }

        /// @return What must not stand there.
        [[nodiscard]] std::optional<HereMistake> mistake()
        {
            while (_position < _rest.size() && !_mistake)
                readNext();
            if (!_mistake && !_openHint.empty())
                fail("the command behind it, which would stand below the text", _openHint);
            return _mistake;
        }

      private:
        void fail(std::string_view what, std::string_view hint = RestBelowHint) noexcept
        {
            _mistake = HereMistake { .what = what, .hint = hint };
        }

        /// @return What to do about something that is no command: another one can have to stand there.
        [[nodiscard]] std::string_view hintHere() const noexcept
        {
            return _openHint.empty() ? RestBelowHint : _openHint;
        }

        /// Fails because of a quote that nothing closes. In `// it's`, a comment was meant.
        void failOpenString() noexcept
        {
            if (_slashesHint)
                fail("a comment", *_slashesHint);
            else
                fail("a string that goes on below");
        }

        void readNext()
        {
            auto const rest = _rest.substr(_position);
            auto const character = rest.front();
            auto const isBehindBlank = _position == 0 || Blanks.contains(_rest[_position - 1]);
            if (Blanks.contains(character) || character == '\r')
            {
                ++_position;
            }
            else if ((character == '#' && (isBehindBlank || _isAtStart)) || rest.starts_with("(*"))
            {
                fail("a comment", hintHere());
            }
            else if (rest.starts_with("|>"))
            {
                fail("'|>'",
                     "keep the output first: let text = $(cat <<EOF, with the ')' below the end word, and "
                     "then "
                     "text |> println");
            }
            else if (rest.starts_with("<<<"))
            {
                _position += 3;
            }
            else if (rest.starts_with("<<"))
            {
                _position += readHereOperator(rest).length;
            }
            else if (rest.starts_with("&>") || character == '<' || character == '>')
            {
                readRedirect(rest);
            }
            else if (auto const* const separator = findRowIf(HereSeparators, [&](HereSeparator const& each) {
                         return rest.starts_with(each.text);
                     }))
            {
                _position += separator->text.size();
                _openHint = separator->openHint;
                _isAtStart = true;
            }
            else
            {
                readWord(rest);
            }
        }

        void readRedirect(std::string_view rest) noexcept
        {
            auto const length = rest.find_first_not_of("<>&");
            _position += std::min(length, rest.size());
        }

        void readWord(std::string_view rest)
        {
            auto const character = rest.front();
            if (_isAtStart)
            {
                auto const kind = classifyStart(rest, _scope).kind;
                auto const isCommand = kind == StartKind::Command || kind == StartKind::Truth
                                       || kind == StartKind::Export || kind == StartKind::Variables
                                       || kind == StartKind::Exit;
                if (!isCommand)
                {
                    fail("a definition or an expression", hintHere());
                    return;
                }
            }
            if (character == '/' && startsLineComment(rest) && !_slashesHint)
                _slashesHint = hintHere();
            _isAtStart = false;
            _openHint = {};
            if (character == '\\')
            {
                if (rest.size() == 1 || rest == "\\\r")
                    fail("a '\\' at the end",
                         "write the rest on this line, in front of the text, as in cat <<EOF -n");
                _position += 2;
            }
            else if (character == '"')
            {
                auto const length = quotedLength(rest.substr(1));
                if (!length)
                    failOpenString();
                _position += length.value_or(0) + 2;
            }
            else if (character == '\'')
            {
                auto const end = rest.find('\'', 1);
                if (end == std::string_view::npos)
                    failOpenString();
                _position += end == std::string_view::npos ? rest.size() : end + 1;
            }
            else if (rest.starts_with("$("))
            {
                auto const length = substitutionLength(rest);
                if (!length)
                    fail("a '$(…)' that goes on below");
                else if (rest.substr(0, *length).contains("<<"))
                    fail("a '<<' inside of '$(…)'");
                _position += length.value_or(rest.size());
            }
            else if (character == '(' || character == ')')
            {
                fail("parentheses");
            }
            else
            {
                auto const length = rest.find_first_of(" \t\r\\\"'|&;<>()$");
                _position += std::max(std::min(length, rest.size()), std::size_t { 1 });
            }
        }

        std::string_view _rest;
        WordScope const& _scope;
        std::size_t _position = 0;
        std::optional<HereMistake> _mistake;
        std::string_view _openHint;                   ///< If a command has to follow, what to do without one.
        std::optional<std::string_view> _slashesHint; ///< Behind a `//`, what to do if it starts a comment.
        bool _isAtStart = false;                      ///< Whether a command starts here.
    };
} // namespace

std::optional<HereMistake> whatCannotFollowHereWord(std::string_view rest, WordScope const& scope)
{
    return BehindHereWord { rest, scope }.mistake();
}

namespace
{
    /// The tokens of a bracket.
    struct BracketTokens
    {
        Token open;
        Token close;
    };

    constexpr auto Brackets = std::to_array<BracketTokens>({
        { .open = Token::RndOpen, .close = Token::RndClose },
        { .open = Token::DollarRndOpen, .close = Token::RndClose },
        { .open = Token::BracketOpen, .close = Token::BracketClose },
        { .open = Token::BraceOpen, .close = Token::BraceClose },
        // The hole of a `$"…"`.
        { .open = Token::FStringExprStart, .close = Token::FStringExprEnd },
    });

    /// @param tokens All tokens up to a place that is read without a mistake.
    /// @return Whether a bracket, `$(` or hole is open behind them; also if they do not fit together, since
    ///         then nobody knows.
    [[nodiscard]] bool isInBrackets(std::span<LineToken const> tokens)
    {
        auto closers = std::vector<Token> {};
        for (auto const& token: tokens)
        {
            if (auto const* const opened = findRow(Brackets, token.kind, &BracketTokens::open))
                closers.push_back(opened->close);
            else if (findRow(Brackets, token.kind, &BracketTokens::close) == nullptr)
                continue;
            else if (closers.empty() || closers.back() != token.kind)
                return true;
            else
                closers.pop_back();
        }
        return !closers.empty();
    }

    /// @param behind What follows a `<<WORD` in brackets on its line, without the blanks around it.
    /// @return What to do about it.
    [[nodiscard]] std::string hintInBrackets(std::string_view behind)
    {
        if (std::string_view { ")]}" }.contains(behind.front()))
            return "close the bracket in a line below the end word";
        if (behind == "\\")
            return "leave the '\\' out, and write the rest below the end word";
        return std::format("write '{}' in a line below the end word", shownCode(behind));
    }
} // namespace

bool takesTextWhenRefused(HereOperator const& operation, WordScope const& scope)
{
    return operation.delimiter
           && (operation.delimiter->expansion == HereExpansion::Literal
               || scope.meaningOf(operation.delimiter->text).kind == WordKind::Unknown);
}

namespace
{
    /// How a line of the operator is told apart from its text.
    enum class OperatorLine : uint8_t
    {
        Physical, ///< The rule: the text starts in the next line.
        Joined,   ///< As other shells: behind a `\`, the line goes on.
    };

    /// The raw text does not tell what is a comment, except for a `#` behind a blank in the first line with
    /// only plain words in front of it: nothing can be open there.
    /// @param line The first line of a source.
    /// @return The line without such a comment.
    [[nodiscard]] std::string_view withoutPlainComment(std::string_view line) noexcept
    {
        auto const found = line.find_first_of("#\"'`\\$()[]{}");
        if (found == std::string_view::npos || line[found] != '#')
            return line;
        auto const front = line.substr(0, found);
        auto const words = withoutBlanksBehind(front);
        // In `<< #`, the `#` is the end word.
        auto const isBehindOperator = words.ends_with('<') || words.ends_with("<<-");
        return words.size() == front.size() || isBehindOperator ? line : front;
    }

    [[nodiscard]] bool isHereTextOpenBy(OperatorLine kind, std::string_view source, WordScope const& scope)
    {
        auto isFirst = true;
        while (!source.empty())
        {
            auto joined = std::string {};
            while (true)
            {
                auto const end = source.find('\n');
                auto physical = source.substr(0, end);
                source.remove_prefix(end == std::string_view::npos ? source.size() : end + 1);
                if (physical.ends_with('\r'))
                    physical.remove_suffix(1);
                joined += physical;
                if (kind == OperatorLine::Physical || source.empty() || !isContinuedBelow(joined))
                    break;
                joined.pop_back();
            }
            auto line = std::string_view { joined };
            if (std::exchange(isFirst, false))
                line = withoutPlainComment(line);
            auto delimiters = std::vector<HereDelimiter> {};
            for (auto at = line.find("<<"); at != std::string_view::npos; at = line.find("<<"))
            {
                line.remove_prefix(at);
                if (line.starts_with("<<<"))
                {
                    line.remove_prefix(3);
                    continue;
                }
                auto operation = readHereOperator(line);
                if (operation.delimiter && !(operation.isSpaced && !takesTextWhenRefused(operation, scope)))
                    delimiters.push_back(std::move(*operation.delimiter));
                line.remove_prefix(operation.length);
            }
            if (delimiters.empty())
                continue;
            auto const length = hereTextsLength(source, delimiters);
            if (!length)
                return true;
            source.remove_prefix(*length);
        }
        return false;
    }
} // namespace

std::set<std::string, std::less<>> hereWordsIn(std::string_view source)
{
    auto words = std::set<std::string, std::less<>> {};
    for (auto at = source.find("<<"); at != std::string_view::npos; at = source.find("<<", at + 1))
        if (auto const operation = readHereOperator(source.substr(at)); operation.delimiter)
            words.insert(operation.delimiter->text);
    return words;
}

bool isHereTextOpen(std::string_view source, WordScope const& scope)
{
    // The line is refused, so whichever holds back more is right.
    return isHereTextOpenBy(OperatorLine::Physical, source, scope)
           || isHereTextOpenBy(OperatorLine::Joined, source, scope);
}

bool startsRefusedComment(char before) noexcept
{
    return before == ' ' || before == '\t' || before == '\r' || before == '\n';
}

std::optional<std::pair<HereDelimiter, std::size_t>> readHereDelimiter(std::string_view rest,
                                                                       TabHandling tabs)
{
    auto word = readEndWord(rest);
    if (!word.isAllowed)
        return std::nullopt;
    auto const length = word.length;
    return std::pair { delimiterOf(std::move(word), tabs), length };
}

HereOperator readHereOperator(std::string_view text)
{
    auto const line = text.substr(0, text.find('\n'));
    auto const tabs = line.starts_with("<<-") ? TabHandling::Remove : TabHandling::Keep;
    auto const operation = std::size_t { tabs == TabHandling::Remove ? 3U : 2U };
    auto const start = std::min(line.find_first_not_of(" \t", operation), line.size());
    auto word = readEndWord(line.substr(start));
    auto const isSpaced = start != operation;
    if (word.length == 0 || (isSpaced && isDigit(word.text.empty() ? '\0' : word.text.front())))
        return { .length = operation };
    auto const length = start + word.length;
    return { .length = length, .isSpaced = isSpaced, .delimiter = delimiterOf(std::move(word), tabs) };
}

namespace
{
    [[nodiscard]] std::vector<std::string_view> linesOf(std::string_view text)
    {
        auto result = std::vector<std::string_view> {};
        for (auto const part: text | std::views::split('\n'))
            result.emplace_back(part);
        return result;
    }

    [[nodiscard]] std::string_view withoutReturn(std::string_view line) noexcept
    {
        return line.substr(0, line.size() - (line.ends_with('\r') ? 1 : 0));
    }

    /// @return The index of the line behind the one with the end word of a here-document whose text starts in
    ///         the line `body`; nothing if the word does not come.
    [[nodiscard]] std::optional<std::size_t> lineBehindHereText(std::span<std::string_view const> lines,
                                                                std::size_t body,
                                                                HereDelimiter const& delimiter)
    {
        for (auto const index: std::views::iota(std::min(body, lines.size()), lines.size()))
        {
            auto text = withoutReturn(lines[index]);
            if (delimiter.tabs == TabHandling::Remove)
                text.remove_prefix(std::min(text.find_first_not_of('\t'), text.size()));
            auto const isJoined = delimiter.expansion == HereExpansion::Expanded && index > body
                                  && joinsNextLine(withoutReturn(lines[index - 1]));
            if (!isJoined && text == delimiter.text)
                return index + 1;
        }
        return std::nullopt;
    }

    /// A line of code, which goes on behind each `\`.
    struct LogicalLine
    {
        std::string text;    ///< The lines without the `\`.
        std::size_t next {}; ///< The index of the line behind it.
    };

    /// @return The line of code that starts in the line `first`.
    [[nodiscard]] LogicalLine logicalLineAt(std::span<std::string_view const> lines, std::size_t first)
    {
        auto result = LogicalLine { .text = std::string { withoutReturn(lines[first]) }, .next = first + 1 };
        // The text of a here-document starts in the next line, also behind a `\`.
        while (result.next < lines.size() && isContinuedBelow(result.text)
               && hereDelimitersIn(result.text).empty())
        {
            result.text.pop_back();
            result.text += withoutReturn(lines[result.next]);
            ++result.next;
        }
        return result;
    }
} // namespace

SourceLine lastLineOfCode(std::string_view source)
{
    auto const lines = linesOf(source);
    auto last = std::size_t { 0 };
    auto next = std::size_t { 0 };
    while (next < lines.size())
    {
        auto const logical = logicalLineAt(lines, next);
        last = logical.next - 1;
        next = logical.next;
        for (auto const& delimiter: hereDelimitersIn(logical.text))
            next = lineBehindHereText(lines, next, delimiter).value_or(lines.size());
    }
    return { .number = static_cast<uint32_t>(last + 1), .text = lines.empty() ? source : lines[last] };
}

std::optional<std::size_t> hereTextsLength(std::string_view below, std::span<HereDelimiter const> delimiters)
{
    auto const lines = linesOf(below);
    auto next = std::size_t { 0 };
    for (auto const& delimiter: delimiters)
    {
        auto const behind = lineBehindHereText(lines, next, delimiter);
        if (!behind)
            return std::nullopt;
        next = *behind;
    }
    return next < lines.size() ? static_cast<std::size_t>(lines[next].data() - below.data()) : below.size();
}

std::vector<HereDelimiter> hereDelimitersIn(std::string_view line)
{
    auto delimiters = std::vector<HereDelimiter> {};
    auto const code = withoutBlanks(line);
    if (code.starts_with('#') || code.starts_with("//"))
        return delimiters;
    // In a construct such as `let h = f << g`, a blank behind `<<` composes; a command in it has a `&`.
    auto const isConstruct = findWord(simpleName(code)) != nullptr && !code.contains('&');
    while (true)
    {
        // A comment ends what the line says.
        auto const found = findOutside(line, [](std::string_view rest) {
            return rest.starts_with("<<") || rest.starts_with(" #") || rest.starts_with("\t#")
                   || rest.starts_with("(*");
        });
        if (found >= line.size() || line[found] != '<')
            return delimiters;
        line.remove_prefix(found);
        if (line.starts_with("<<<"))
        {
            line.remove_prefix(3);
            continue;
        }
        auto operation = readHereOperator(line);
        line.remove_prefix(operation.length);
        if (operation.delimiter && !(operation.isSpaced && isConstruct))
            delimiters.push_back(std::move(*operation.delimiter));
    }
}

/// Reads `<<EOF` with its lines, or `<<< word`. The current token is the operator. The result has the text as
/// its target until takeHereInput() moves it to the command.
Redirect Parser::parseHereRedirect()
{
    auto const operation = peek();
    auto const start = operation.range;
    take();
    auto value = operation.kind == Token::LessLessLess
                     ? parseHereString()
                     : parseHereDocument(operation.kind == Token::LessLessDash ? TabHandling::Remove
                                                                               : TabHandling::Keep);
    // The word can stand in the next line, which is not there yet.
    auto const line = _cursor.sourceBehind(start);
    if (_failed && !line.contains('\n') && isContinuedBelow(line))
        _isIncomplete = true;
    auto const range = spanFrom(start);
    _hereOperators.push_back(start);
    // What the command reads is named by the operator and its word, not by the lines of the text.
    value->range = range;
    return { .kind = RedirectKind::HereText,
             .range = range,
             .target = CommandArgument {
                 .kind = ArgumentKind::Value, .range = range, .parts = {}, .value = std::move(value) } };
}

/// Reads the word behind `<<<` and gives it with a line break.
ExprPtr Parser::parseHereString()
{
    if (isBoundary(peek()) || at(Token::EndOfInput))
        failIncurably("a word after '<<<'");
    if (at(Token::Identifier) && peek().text.starts_with("..."))
        fail(peek().range, "'<<<' takes one word", R"(write <<< (join "\n" list))");
    if (_failed)
        return errorExpr();
    auto argument = parseCommandArgument(CommandPart::Target);
    if (_failed)
        return errorExpr();
    // Patterns are no patterns here, so such a word is one text.
    auto const isPlain =
        argument.kind == ArgumentKind::Word && std::ranges::none_of(argument.parts, [](WordPart const& part) {
            return part.value || part.kind == WordPartKind::Home;
        });
    if (isPlain)
    {
        auto text = std::string {};
        for (auto const& part: argument.parts)
            text += part.text;
        return make<Expr>(argument.range, StringLit { .value = text + '\n' });
    }
    auto word = makeText(std::move(argument));
    auto const range = word->range;
    if (auto* const literal = std::get_if<StringLit>(&word->node))
    {
        literal->value += '\n';
        return word;
    }
    auto parts = std::vector<ExprPtr> {};
    parts.push_back(std::move(word));
    parts.push_back(make<Expr>(range, StringLit { .value = "\n" }));
    return make<Expr>(range, Interpolation { .parts = std::move(parts) });
}

/// Says that there are no here-documents yet. Its lines are taken out already.
/// @param place Where the `<<` or its word stands.
void Parser::refuseHereDocument(SourceRange const& place)
{
    fail(place,
         "here-documents come with the next version",
         "give the text with '<<<', or pipe it into the command");
}

/// Refuses the part if it has a `<<` that starts a here-document and was not read as one, since there is no
/// place for it. Its lines are text all the same: the line is incomplete until the end word comes.
/// @param firstToken The first of the tokens of the part.
void Parser::refuseHereOperators(std::size_t firstToken)
{
    auto delimiters = std::vector<HereDelimiter> {};
    auto place = SourceRange {};
    for (auto const& token: _taken | std::views::drop(firstToken))
    {
        if (token.kind != Token::LessLess && token.kind != Token::LessLessDash)
            continue;
        if (std::ranges::any_of(_hereOperators, [&](SourceRange const& each) {
                return each.line == token.range.line && each.column == token.range.column;
            }))
            continue;
        auto operation = readHereOperator(_cursor.restOfLine(token.range));
        if (!operation.delimiter || operation.isSpaced)
            continue;
        if (delimiters.empty())
            place = token.range;
        delimiters.push_back(std::move(*operation.delimiter));
    }
    if (delimiters.empty())
        return;
    if (!hereTextsLength(_cursor.textBelow(place), delimiters))
    {
        _isIncomplete = true;
        fail(place,
             "the here-document is not closed",
             std::format("write a line with only {}", delimiters.back().text));
        return;
    }
    if constexpr (HereDocuments == HereDocumentSupport::Refused)
    {
        refuseHereDocument(place);
        return;
    }
    fail(place,
         "'<<' in front of a word starts a here-document, which cannot stand here",
         "write '&' in front of a command, or a blank behind '<<' to compose functions");
}

/// Reads the delimiter behind `<<` and takes the lines of the text out of the source.
ExprPtr Parser::parseHereDocument(TabHandling tabs)
{
    auto const found =
        isBoundary(peek()) ? std::nullopt : readHereDelimiter(_cursor.restOfLine(peek().range), tabs);
    if (!found)
    {
        fail(peek().range, "expected a word that ends the here-document", "write <<EOF, or <<'EOF'");
        return errorExpr();
    }
    auto const& delimiter = found->first;
    auto const range = peek().range;
    // Looked at now, since reading on moves the source.
    auto const behind =
        std::string { withoutBlanksBehind(withoutBlanks(_cursor.restOfLine(range).substr(found->second))) };
    auto const mistake = whatCannotFollowHereWord(_cursor.restOfLine(range).substr(found->second), *_scope);
    auto const mustEndLine = !behind.empty() && isInBrackets(_taken);
    if (at(Token::DblQuoteStart))
    {
        if (!_cursor.takeQuoted(ReadMode::Command))
            failUnclosedString(range);
        else
            readFirst();
    }
    else
    {
        take();
    }
    if (_failed)
        return errorExpr();
    auto const raw = _cursor.takeHereDocument(delimiter);
    if (!raw)
    {
        // More lines can bring the end, so this is no mistake yet.
        _isIncomplete = true;
        fail(range,
             "the here-document is not closed",
             std::format("write a line with only {}", delimiter.text));
        return errorExpr();
    }
    readFirst();
    if constexpr (HereDocuments == HereDocumentSupport::Refused)
        refuseHereDocument(range);
    // The line is incomplete up to the end word all the same, so that its text never runs.
    if (mustEndLine)
        fail(range,
             "inside of brackets and '$(…)', '<<' and its word are the last thing on their line",
             hintInBrackets(behind));
    else if (mistake)
        fail(range,
             std::format("only more of the command line can follow '<<' and its word, not {}", mistake->what),
             std::string { mistake->hint });
    // For showing the line, the text is a string: a `#` in it starts no comment.
    if (!raw->text.empty())
        _taken.push_back({ .kind = Token::String, .range = raw->range, .isHereText = true });
    auto value = delimiter.expansion == HereExpansion::Literal
                     ? make<Expr>(raw->range, StringLit { .value = raw->text })
                     : expandText(*raw, ExpansionPlace::HereDocument);
    _cursor.dropHereDocument();
    readFirst();
    return value;
}

/// Moves the text of a here-document or here-string of a command to its input, and fails if it cannot have
/// one there.
void Parser::takeHereInput(CommandExpr& command)
{
    auto const isHere = [](Redirect const& redirect) {
        return redirect.kind == RedirectKind::HereText;
    };
    for (auto& stage: command.stages)
    {
        auto* const program = std::get_if<ProgramStage>(&stage);
        if (program == nullptr)
            continue;
        auto& redirects = program->redirects;
        auto const found = std::ranges::find_if(redirects, isHere);
        if (found == redirects.end())
            continue;
        if (&stage != &command.stages.front())
            fail(found->range,
                 "only the first command of a pipeline can have a here-document or here-string",
                 "move it to the first command");
        else if (std::ranges::count_if(redirects, isHere) > 1)
            fail(std::ranges::find_if(std::next(found), redirects.end(), isHere)->range,
                 "a command can have only one here-document or here-string",
                 "join the texts");
        else if (auto const file = std::ranges::find(redirects, RedirectKind::Input, &Redirect::kind);
                 file != redirects.end())
            fail(found->range,
                 "a command cannot read a file and a here-document or here-string",
                 "remove one of the two");
        command.input = std::move(found->target->value);
        redirects.erase(found);
    }
}

} // namespace endo::frontend::syntax
