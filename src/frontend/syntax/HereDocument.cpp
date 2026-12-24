// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <iterator>
#include <ranges>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include <frontend/syntax/HereDocument.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/PromptText.hpp>
#include <frontend/syntax/PromptWords.hpp>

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
    /// What a line of code is inside of, character by character.
    class CodeReader
    {
      public:
        /// Reads a character that is no line break.
        /// @return How many characters it takes with what belongs to it.
        [[nodiscard]] std::size_t read(std::string_view rest, char before) noexcept
        {
            constexpr auto CommentStarts = std::string_view { " \t\r\n;|&(" };
            auto const character = rest.front();
            if (_isHashComment)
                return 1;
            if (_commentDepth > 0)
            {
                if (rest.starts_with("*)"))
                {
                    --_commentDepth;
                    return 2;
                }
                return 1;
            }
            if (character == '\\' && _quote != '\'' && rest.size() > 1 && rest[1] != '\n' && rest[1] != '\r')
                return 2;
            if (_quote != '\0')
            {
                if (character == _quote)
                    _quote = '\0';
                return 1;
            }
            if (character == '"' || character == '\'')
                _quote = character;
            else if (character == '#' && CommentStarts.contains(before))
                _isHashComment = true;
            else if (rest.starts_with("(*") && CommentStarts.contains(before))
            {
                ++_commentDepth;
                return 2;
            }
            return 1;
        }

        /// Reads the end of a line.
        /// @param line The line that ends here.
        /// @return Whether the line of code goes on.
        [[nodiscard]] bool endLine(std::string_view line) noexcept
        {
            if (std::exchange(_isHashComment, false))
                return false;
            return _quote != '\0' || _commentDepth > 0 || isContinuedBelow(line);
        }

        [[nodiscard]] bool isOpen() const noexcept { return _quote != '\0' || _commentDepth > 0; }

      private:
        char _quote = '\0';
        std::size_t _commentDepth = 0;
        bool _isHashComment = false;
    };

    /// @return The number of lines that the `\` at their ends join, without looking into them.
    [[nodiscard]] std::size_t joinedLinesFrom(std::string_view text)
    {
        auto count = std::size_t { 1 };
        for (auto end = text.find('\n');
             end != std::string_view::npos && isContinuedBelow(text.substr(0, end));
             end = text.find('\n'))
        {
            text.remove_prefix(end + 1);
            ++count;
        }
        return count;
    }
} // namespace

std::size_t codeLinesFrom(std::string_view text)
{
    auto reader = CodeReader {};
    auto count = std::size_t { 1 };
    auto lineStart = std::size_t { 0 };
    auto position = std::size_t { 0 };
    while (position < text.size())
    {
        if (text[position] != '\n')
        {
            position += reader.read(text.substr(position), position > 0 ? text[position - 1] : '\n');
            continue;
        }
        auto line = text.substr(lineStart, position - lineStart);
        if (line.ends_with('\r'))
            line.remove_suffix(1);
        if (!reader.endLine(line))
            return count;
        ++count;
        lineStart = ++position;
    }
    // A string or comment that never ends is a mistake, which must not take all that follows.
    return reader.isOpen() ? joinedLinesFrom(text) : count;
}

bool goesOnBelow(std::string_view line)
{
    return codeLinesFrom(std::string { line } + "\n ") > 1;
}

bool takesTextWhenRefused(HereOperator const& operation, WordScope const& scope)
{
    return operation.delimiter
           && (operation.delimiter->expansion == HereExpansion::Literal
               || scope.meaningOf(operation.delimiter->text).kind == WordKind::Unknown);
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
        // All lines are views into one source, which goes on behind the first of them.
        auto const* const begin = lines[first].data();
        auto const* const end = lines.back().data() + lines.back().size();
        auto const count = codeLinesFrom(std::string_view { begin, end });
        auto result = LogicalLine { .text = std::string { withoutReturn(lines[first]) }, .next = first + 1 };
        while (result.next < std::min(first + count, lines.size()))
        {
            // Without the `\`; inside of a string, the line break is part of it.
            if (isContinuedBelow(result.text))
                result.text.pop_back();
            else
                result.text += '\n';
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
        fail(peek().range, "'<<<' takes one word", "write <<< (join \"\\n\" list)");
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
