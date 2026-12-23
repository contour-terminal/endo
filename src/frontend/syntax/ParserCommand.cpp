// SPDX-License-Identifier: Apache-2.0
// Commands: `& program arguments | …`.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <limits>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// A token that has a meaning in other shells or in an expression, but none in a command. `{}` in the
    /// message stands for the token.
    struct ForeignOperator
    {
        Token kind;               ///< The token.
        std::string_view message; ///< What is wrong.
        std::string_view hint;    ///< What to write instead.
    };

    constexpr auto NoMeaning = std::string_view { "{} has no meaning in a command" };
    constexpr auto QuoteHint =
        std::string_view { "if it belongs to an argument, put the argument in quotes" };
    constexpr auto SeparatorHint =
        std::string_view { "write each command on a line of its own, or put it in parentheses" };
    constexpr auto NoHereDocument = std::string_view { "'<<' is only available at the prompt" };
    constexpr auto InputHint = std::string_view { "read the input from a file with '<', or from a command" };

    constexpr auto ForeignOperators = std::array {
        ForeignOperator { .kind = Token::AmpAmp,
                          .message = "'&&' between commands is only available at the prompt",
                          .hint = "write each command on a line of its own; one that fails ends the rest" },
        ForeignOperator { .kind = Token::PipePipe,
                          .message = "'||' between commands is only available at the prompt",
                          .hint = "handle the error with 'try … with', or 'match (& command) with'" },
        ForeignOperator { .kind = Token::Ampersand,
                          .message = "running a command in the background is only available at the prompt",
                          .hint = QuoteHint },
        ForeignOperator { .kind = Token::LessLess, .message = NoHereDocument, .hint = InputHint },
        ForeignOperator { .kind = Token::LessLessDash, .message = NoHereDocument, .hint = InputHint },
        ForeignOperator { .kind = Token::LessLessLess,
                          .message = "'<<<' is only available at the prompt",
                          .hint = InputHint },
        ForeignOperator { .kind = Token::Semicolon,
                          .message = "';' does not separate commands in files",
                          .hint = SeparatorHint },
        ForeignOperator { .kind = Token::DblSemicolon,
                          .message = "';' does not separate commands in files",
                          .hint = SeparatorHint },
        ForeignOperator { .kind = Token::GreaterEqual, .message = NoMeaning, .hint = QuoteHint },
        ForeignOperator { .kind = Token::LessEqual, .message = NoMeaning, .hint = QuoteHint },
        ForeignOperator { .kind = Token::LeftArrow, .message = NoMeaning, .hint = QuoteHint },
        ForeignOperator { .kind = Token::NotEqual, .message = NoMeaning, .hint = QuoteHint },
    };

    /// The tokens that start a word or a value.
    constexpr auto ArgumentStarts = std::array {
        Token::Identifier, Token::String, Token::DblQuoteStart, Token::FStringStart, Token::RndOpen
    };

    /// The tokens of redirects.
    constexpr auto RedirectOperators =
        std::array { Token::Greater, Token::GreaterGreater, Token::GreaterAmp, Token::Less };

    /// How a redirect is written: its operator, and what touches it on the left.
    struct RedirectInfo
    {
        std::string_view source; ///< `2`, `&` or nothing.
        Token kind;              ///< The operator.
        RedirectKind redirect;   ///< What it does.
    };

    constexpr auto RedirectInfos = std::array {
        RedirectInfo { .source = "", .kind = Token::Less, .redirect = RedirectKind::Input },
        RedirectInfo { .source = "", .kind = Token::Greater, .redirect = RedirectKind::Output },
        RedirectInfo { .source = "", .kind = Token::GreaterGreater, .redirect = RedirectKind::AppendOutput },
        RedirectInfo { .source = "2", .kind = Token::Greater, .redirect = RedirectKind::Errors },
        RedirectInfo { .source = "2", .kind = Token::GreaterGreater, .redirect = RedirectKind::AppendErrors },
        RedirectInfo { .source = "&", .kind = Token::Greater, .redirect = RedirectKind::Both },
        RedirectInfo { .source = "&", .kind = Token::GreaterGreater, .redirect = RedirectKind::AppendBoth },
        RedirectInfo { .source = "2", .kind = Token::GreaterAmp, .redirect = RedirectKind::ErrorsToOutput },
    };

    /// A name of a program that means something else in other shells.
    struct ForeignProgram
    {
        std::string_view name;    ///< The name.
        std::string_view message; ///< What is wrong.
        std::string_view hint;    ///< What to write instead.
    };

    constexpr auto ForeignPrograms = std::array {
        ForeignProgram { .name = "!",
                         .message = "'!' in front of a command is only available at the prompt",
                         .hint = "compare the result of (& command) instead" },
        ForeignProgram { .name = "[",
                         .message = "'[' is not available in files",
                         .hint = "write a condition, such as: if exists path then" },
        ForeignProgram { .name = "[[",
                         .message = "'[[' is not available in files",
                         .hint = "write a condition, such as: if exists path then" },
    };

    /// The words that end a branch, but would be read as arguments.
    constexpr auto BranchWords = std::array { Word::Else, Word::Elif };

    /// The character that the lexer puts in place of bytes that are no UTF-8.
    constexpr auto Replacement = std::string_view { "\uFFFD" };

    constexpr auto NoPosition = std::numeric_limits<std::size_t>::max();

    [[nodiscard]] constexpr bool isDigit(char character) noexcept
    {
        return character >= '0' && character <= '9';
    }

    [[nodiscard]] constexpr bool isLetter(char character) noexcept
    {
        return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
    }

    /// @return Whether a text can be the name of an environment variable.
    [[nodiscard]] constexpr bool isVariableName(std::string_view text) noexcept
    {
        return !text.empty() && !isDigit(text.front()) && std::ranges::all_of(text, [](char character) {
            return isDigit(character) || isLetter(character) || character == '_';
        });
    }

    /// @return Whether a text is a name of a value.
    [[nodiscard]] bool isValueName(std::string_view text) noexcept
    {
        return !text.empty() && !isDigit(text.front()) && text.front() != '-' && isNameText(text);
    }

    /// @return Whether a word is a path of Windows from its root, in which a backslash can only be a
    /// separator.
    [[nodiscard]] constexpr bool isWindowsPath(std::string_view text) noexcept
    {
        return text.starts_with(R"(\\)")
               || (text.size() > 2 && isLetter(text.front()) && text.substr(1).starts_with(R"(:\)"));
    }

    /// Finds the pairs of brackets with a meaning: `[…]` that is not empty, and `{…}` with a comma or two
    /// dots in it and not in other braces.
    /// @return For each character of a text the position of the bracket that closes such a pair, or
    /// NoPosition.
    ///         Empty if there are no brackets.
    [[nodiscard]] std::vector<std::size_t> closersOf(std::string_view text)
    {
        struct OpenBrace
        {
            std::size_t position;
            bool hasAlternatives;
        };

        if (text.find_first_of("[{") == std::string_view::npos)
            return {};
        auto closers = std::vector(text.size(), NoPosition);
        auto braces = std::vector<OpenBrace> {};
        auto brackets = std::vector<std::size_t> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, text.size()))
        {
            auto const rest = text.substr(index);
            if (rest.front() == '{')
            {
                braces.push_back({ .position = index, .hasAlternatives = false });
            }
            else if (rest.front() == '[')
            {
                brackets.push_back(index);
            }
            else if (rest.front() == '}' && !braces.empty())
            {
                if (braces.back().hasAlternatives)
                    closers[braces.back().position] = index;
                braces.pop_back();
            }
            else if (rest.front() == ']' && !brackets.empty())
            {
                if (brackets.back() + 1 != index)
                    closers[brackets.back()] = index;
                brackets.pop_back();
            }
            else if ((rest.front() == ',' || rest.starts_with("..")) && !braces.empty())
            {
                braces.back().hasAlternatives = true;
            }
        }
        return closers;
    }

    /// Divides a bare word into its parts.
    class BareWord
    {
      public:
        /// @param text The word.
        /// @param range Where it stands.
        BareWord(std::string_view text, SourceRange range):
            _text { text }, _closers { closersOf(text) }, _place { range }
        {
        }

        /// @param isStart Whether a `~` at the start stands for a home directory.
        /// @return The parts.
        [[nodiscard]] std::vector<WordPart> split(bool isStart) &&
        {
            if (isStart && _text.starts_with('~'))
                splitHome();
            while (_position < _text.size())
            {
                auto const [kind, length] = specialPartHere();
                if (kind == WordPartKind::Text)
                {
                    _position += length;
                    continue;
                }
                add(WordPartKind::Text, _position);
                add(kind, _position + length);
                _position = _start;
            }
            add(WordPartKind::Text, _text.size());
            return std::move(_parts);
        }

      private:
        /// A part that starts somewhere.
        struct Found
        {
            WordPartKind kind;
            std::size_t length;
        };

        /// `~` or `~user`, up to the first slash.
        void splitHome()
        {
            auto const end = std::min(_text.find('/'), _text.size());
            auto const isUser = std::ranges::all_of(_text.substr(1, end - 1), [](char character) {
                return isLetter(character) || isDigit(character)
                       || std::string_view { "_-." }.contains(character);
            });
            if (!isUser)
                return;
            add(WordPartKind::Home, end);
            _parts.back().text.erase(0, 1);
            _position = end;
        }

        [[nodiscard]] Found specialPartHere() const noexcept
        {
            auto const character = _text[_position];
            if (character == '*')
                return { .kind = WordPartKind::Glob,
                         .length =
                             std::min(_text.find_first_not_of('*', _position), _text.size()) - _position };
            if (character == '?')
                return { .kind = WordPartKind::Glob, .length = 1 };
            auto const closer = _closers.empty() ? NoPosition : _closers[_position];
            if (closer == NoPosition)
                return { .kind = WordPartKind::Text, .length = 1 };
            return { .kind = character == '[' ? WordPartKind::Glob : WordPartKind::Braces,
                     .length = closer + 1 - _position };
        }

        /// Adds the text from the end of the last part on, unless it is empty.
        /// @param kind What it is.
        /// @param end Where it ends.
        void add(WordPartKind kind, std::size_t end)
        {
            if (end <= _start)
                return;
            auto const text = _text.substr(_start, end - _start);
            auto const isInside = [](char character) {
                return (static_cast<unsigned char>(character) & 0b1100'0000U) == 0b1000'0000U;
            };
            _place.endLine = _place.line;
            _place.endColumn =
                _place.column
                + static_cast<uint32_t>(text.size()
                                        - static_cast<std::size_t>(std::ranges::count_if(text, isInside)));
            auto const canMatch =
                kind == WordPartKind::Glob
                || (kind == WordPartKind::Braces && text.find_first_of("*?[") != std::string_view::npos);
            _parts.push_back({ .kind = kind,
                               .range = _place,
                               .text = std::string { text },
                               .value = nullptr,
                               .matching = canMatch ? FileMatching::Possible : FileMatching::None });
            _place.column = _place.endColumn;
            _start = end;
        }

        std::string_view _text;
        std::vector<std::size_t> _closers;
        SourceRange _place; ///< The place of the last part; its column is where the next one starts.
        std::vector<WordPart> _parts;
        std::size_t _start = 0;    ///< The end of the last part.
        std::size_t _position = 0; ///< What has been looked at.
    };

    /// @return Whether a string contains bytes that are no UTF-8. The lexer has replaced them, so the program
    ///         would get another argument than the one that is written.
    [[nodiscard]] bool hasInvalidText(Expr const& string) noexcept
    {
        if (auto const* const literal = std::get_if<StringLit>(&string.node))
            return literal->value.contains(Replacement);
        auto const* const interpolation = std::get_if<Interpolation>(&string.node);
        return interpolation != nullptr && std::ranges::any_of(interpolation->parts, [](ExprPtr const& part) {
                   auto const* const literal = std::get_if<StringLit>(&part->node);
                   return literal != nullptr && literal->value.contains(Replacement);
               });
    }

    /// @return How the name of a program is written.
    [[nodiscard]] ProgramKind kindOf(CommandArgument const& program) noexcept
    {
        if (program.isQuoted())
            return ProgramKind::Quoted;
        auto const isPath = [](WordPart const& part) {
            return part.kind == WordPartKind::Home || part.text.find_first_of(R"(/\)") != std::string::npos;
        };
        return std::ranges::any_of(program.parts, isPath) ? ProgramKind::Path : ProgramKind::Name;
    }
} // namespace

/// Reads a command. The current token is the `&`.
ExprPtr Parser::parseCommand()
{
    auto const nesting = Nesting { *this };
    auto const start = peek().range;
    if (_layout.place == Place::Head)
        fail(start,
             "a command in the head of an 'if', 'while', 'for' or 'match' needs parentheses",
             "put the command in parentheses: (& …)");

    auto command = CommandExpr {};
    auto opener = std::string_view { "&" };
    if (_cursor.next().kind == Token::BraceOpen)
    {
        take();
        command.env = parseEnvironment();
        opener = "}";
        returnToCommand();
    }
    else if (!_failed)
    {
        _cursor.setMode(ReadMode::Command);
        take();
    }

    command.stages.emplace_back(parseProgramStage(opener));
    while (at(Token::Pipe) && !isBoundary(peek()))
    {
        take();
        if (at(Token::RndOpen) && !isBoundary(peek()))
            command.stages.emplace_back(parseFunctionStage());
        else
            command.stages.emplace_back(parseProgramStage("|"));
    }
    endCommand();
    return make<Expr>(spanFrom(start), std::move(command));
}

/// Reads the source behind the last token as words of a command again, after a part that is an expression.
void Parser::returnToCommand()
{
    if (_failed)
        return;
    _cursor.reread(ReadMode::Command);
    readFirst();
}

/// Goes back to reading expressions, and fails if something follows the command that is no part of it.
void Parser::endCommand()
{
    if (_failed)
        return;
    checkComment();
    auto const& token = peek();
    auto const isCloser = at(Token::BracketClose) || at(Token::BraceClose);
    if (isCloser && _layout.surrounding == Surrounding::Statement)
        fail(token.range,
             std::format("{} closes nothing", describe(token)),
             std::format("if it belongs to an argument, put the {} in quotes", describe(token)));
    else
        checkCommandToken();
    if (_failed)
        return;
    _cursor.reread(ReadMode::Expression);
    readFirst();
}

/// Fails if the current token has no meaning in a command.
void Parser::checkCommandToken()
{
    if (isBoundary(peek()))
        return;
    auto const& token = peek();
    if (auto const* const foreign = findRow(ForeignOperators, token.kind, &ForeignOperator::kind))
    {
        auto const message = foreign->message == NoMeaning
                                 ? std::format("{} has no meaning in a command", describe(token))
                                 : std::string { foreign->message };
        fail(token.range, message, std::string { foreign->hint });
        return;
    }
    static_cast<void>(failInvalidToken());
}

/// Fails if a comment behind the last word was probably meant as a path.
void Parser::checkComment()
{
    if (auto const comment = _cursor.pathInComment())
        fail(*comment,
             "'//' starts a comment",
             "put a path that starts with it in quotes, or a space behind the '//'");
}

/// `{ NAME = value; NAME = value }`
std::vector<EnvBinding> Parser::parseEnvironment()
{
    auto const opening = Opening { .text = "{", .range = peek().range };
    take();
    auto bindings = std::vector<EnvBinding> {};
    for (auto& field: parseFields(opening))
    {
        if (!isVariableName(field.name))
            fail(field.range,
                 std::format("'{}' is not the name of an environment variable", field.name),
                 "it consists of letters, digits and '_', and does not start with a digit");
        else if (!field.value)
            fail(field.range,
                 std::format("expected '=' and a value after '{}'", field.name),
                 "write & { NAME = value } program");
        else if (std::ranges::contains(bindings, field.name, &EnvBinding::name))
            fail(field.range, std::format("'{}' is set twice", field.name));
        bindings.push_back(
            { .range = field.range, .name = std::move(field.name), .value = std::move(field.value) });
    }
    return bindings;
}

/// Reads a program with its arguments and redirects.
/// @param opener The token in front of it, for messages.
ProgramStage Parser::parseProgramStage(std::string_view opener)
{
    auto const start = peek().range;
    auto stage = ProgramStage {
        .range = start,
        .kind = ProgramKind::Name,
        .program = { .kind = ArgumentKind::Word, .range = start, .parts = {}, .value = nullptr },
        .arguments = {},
        .redirects = {}
    };
    checkComment();
    auto const isMissing = isBoundary(peek()) || !std::ranges::contains(ArgumentStarts, peek().kind);
    if (at(Token::Ampersand) && !isBoundary(peek()))
        fail(peek().range, "only the first stage of a pipeline has a '&'", "remove this one");
    else if (isMissing && !isBoundary(peek()) && failInvalidToken())
        return stage;
    else if (isMissing)
        failExpected(std::format("a command after '{}'", opener));
    checkProgramName();
    if (_failed)
        return stage;

    stage.program = parseCommandArgument();
    if (stage.program.kind != ArgumentKind::Word)
        fail(stage.program.range,
             "the name of a program cannot be a value",
             R"(write "name", $"{value}", or use the function 'exec')");
    stage.kind = kindOf(stage.program);
    while (!_failed && !isBoundary(peek()))
    {
        checkComment();
        if (startsRedirect())
            stage.redirects.push_back(parseRedirect());
        else if (std::ranges::contains(ArgumentStarts, peek().kind))
            stage.arguments.push_back(parseCommandArgument());
        else
            break;
    }
    stage.range = spanFrom(start);
    return stage;
}

/// Fails if the current token is the name of a program that means something else in other shells.
void Parser::checkProgramName()
{
    auto const& token = peek();
    if (!at(Token::Identifier))
        return;
    auto const text = std::string_view { token.text };
    auto const variable = text.substr(0, std::min(text.find('='), text.size()));
    if (auto const* const foreign = findRow(ForeignPrograms, text, &ForeignProgram::name))
        fail(token.range, std::string { foreign->message }, std::string { foreign->hint });
    else if (variable.size() != text.size() && isVariableName(variable))
        fail(token.range,
             "a variable for a command stands in braces",
             std::format("write & {{ {} = \"{}\" }} program", variable, text.substr(variable.size() + 1)));
}

/// `(function)` behind a `|`.
FunctionStage Parser::parseFunctionStage()
{
    auto const start = peek().range;
    auto function = parseCommandValue();
    auto const isEnd = isBoundary(peek()) || at(Token::Pipe)
                       || !(std::ranges::contains(ArgumentStarts, peek().kind) || startsRedirect());
    if (!isEnd)
        fail(peek().range,
             "a function in a pipeline has no arguments and redirects of its own",
             "write the arguments into the parentheses: (f x)");
    return { .range = spanFrom(start), .function = std::move(function) };
}

/// Reads `(expr)`.
ExprPtr Parser::parseCommandValue()
{
    _cursor.setMode(ReadMode::Expression);
    auto value = parseParen();
    returnToCommand();
    return value;
}

/// Reads an argument, the name of a program or the target of a redirect.
CommandArgument Parser::parseCommandArgument()
{
    auto const start = peek().range;
    auto argument =
        CommandArgument { .kind = ArgumentKind::Word, .range = start, .parts = {}, .value = nullptr };
    auto const isTouched = [this] {
        return !peek().hasSpaceBefore && std::ranges::contains(ArgumentStarts, peek().kind);
    };
    if (at(Token::Identifier) && peek().text.starts_with("..."))
    {
        parseSplat(argument);
    }
    else if (at(Token::RndOpen))
    {
        argument.kind = ArgumentKind::Value;
        argument.value = parseCommandValue();
    }
    else
    {
        do
            parseWordPart(argument.parts);
        while (isTouched() && !at(Token::RndOpen));
    }
    if (isTouched())
        fail(peek().range,
             argument.kind == ArgumentKind::Splat ? "a list of arguments cannot touch a word"
                                                  : "a value in parentheses cannot touch a word",
             argument.kind == ArgumentKind::Splat
                 ? "write ...(list), and a space behind it"
                 : "write $\"…{value}…\" for one argument, or put a space between "
                   "them for two");
    // `~` that touches quotes is no home directory.
    if (argument.parts.size() > 1 && argument.parts[0].kind == WordPartKind::Home && argument.parts[1].value)
    {
        argument.parts[0].kind = WordPartKind::Text;
        argument.parts[0].text.insert(0, 1, '~');
    }
    argument.range = spanFrom(start);
    return argument;
}

/// Reads `...name` or `...(expr)`. Three dots in front of something else, as in `.../x`, are a word like
/// others.
void Parser::parseSplat(CommandArgument& argument)
{
    auto token = peek();
    auto const rest = std::string_view { token.text }.substr(3);
    take();
    auto const isTouched = !peek().hasSpaceBefore && !isBoundary(peek());
    if (rest.empty() && isTouched && at(Token::RndOpen))
    {
        argument.kind = ArgumentKind::Splat;
        argument.value = parseCommandValue();
        return;
    }
    if (isValueName(rest))
    {
        argument.kind = ArgumentKind::Splat;
        auto range = token.range;
        range.column += 3;
        argument.value = make<Expr>(range, Name { .name = std::string { rest } });
        return;
    }
    if (!rest.empty() && rest.front() != '/' && rest.front() != '.')
        fail(token.range, std::format("{} is no list of arguments", describe(token)), "write ...(list)");
    argument.parts = BareWord { token.text, token.range }.split(false);
}

/// Reads a bare word or a string, and adds what it consists of.
/// @param parts The parts of the word so far.
void Parser::parseWordPart(std::vector<WordPart>& parts)
{
    if (at(Token::Identifier))
    {
        checkBareWord();
        auto const token = peek();
        std::ranges::move(BareWord { token.text, token.range }.split(parts.empty()),
                          std::back_inserter(parts));
        take();
        return;
    }
    auto part =
        WordPart { .kind = WordPartKind::Quoted, .range = peek().range, .text = {}, .value = nullptr };
    if (at(Token::String))
    {
        part.value = parseSingleQuoted();
    }
    else
    {
        auto const isInterpolated = at(Token::FStringStart);
        part.kind = isInterpolated ? WordPartKind::Interpolated : WordPartKind::Quoted;
        _cursor.setMode(ReadMode::Expression);
        part.value = isInterpolated ? parseInterpolated() : parseDoubleQuoted();
        returnToCommand();
    }
    part.range = part.value->range;
    if (hasInvalidText(*part.value))
        fail(part.range, "this is not valid UTF-8", "save the file as UTF-8");
    parts.push_back(std::move(part));
}

/// Fails if the current token, a bare word, contains something that means something else than it seems to.
void Parser::checkBareWord()
{
    auto const& token = peek();
    auto const text = std::string_view { token.text };
    auto const range = token.range;
    if (!token.isFirstOnLine && _layout.ifColumn != NoColumn
        && std::ranges::contains(BranchWords, token.word))
        failConstructWord(range, text);

    // Other shells remove a backslash and take away the meaning of what follows.
    auto const isEscape = text.starts_with('\\') && text.substr(1).find_first_of("*?[{~#") == 0;
    auto const isEnd = text.ends_with('\\') && !isWindowsPath(text);
    if (isEscape || isEnd)
        fail(range,
             "a '\\' does not change what follows it in a command",
             "put the whole argument in single quotes, as in 'my file'");
    if (text.contains("{~") || (text.contains(",~") && text.contains('{')))
        fail(range,
             "'~' only stands for the home directory at the start of a word",
             "write the arguments one by one");

    // The lexer divides `->` and `=>` like this, and `>` would create a file.
    auto const isArrow = (text.ends_with('-') || text.ends_with('=')) && _cursor.next().kind == Token::Greater
                         && !_cursor.next().hasSpaceBefore;
    if (isArrow)
        fail(range,
             std::format("'{}>' in a command creates a file", text),
             std::format(
                 "if it is an argument, put '{}>' in quotes; if it belongs to what is around the command, "
                 "put the command in parentheses",
                 text.back()));
}

/// Fails because of a word that would be an argument, but probably belongs to a construct around the command.
void Parser::failConstructWord(SourceRange range, std::string_view word)
{
    fail(range,
         std::format("'{}' would be an argument of the command", word),
         std::format("put the command in parentheses, or '{}' in quotes if it is an argument", word));
}

/// @return Whether a redirect starts at the current token.
bool Parser::startsRedirect()
{
    if (std::ranges::contains(RedirectOperators, peek().kind))
        return true;
    auto const isNumber = at(Token::Identifier) && std::ranges::all_of(peek().text, isDigit);
    if (!isNumber && !at(Token::Ampersand))
        return false;
    auto const& next = _cursor.next();
    return !next.hasSpaceBefore && std::ranges::contains(RedirectOperators, next.kind);
}

/// Fails if a redirect touches a parenthesis, as in `<(command)`.
void Parser::checkProcessSubstitution()
{
    if (std::ranges::contains(RedirectOperators, peek().kind) && _cursor.next().kind == Token::RndOpen
        && !_cursor.next().hasSpaceBefore)
        fail(peek().range,
             std::format("'{}(…)' is only available at the prompt", shownText(peek())),
             "put a space before the '(' if its value is the name of a file");
}

/// Reads a redirect.
Redirect Parser::parseRedirect()
{
    auto const start = peek().range;
    auto source = std::string {};
    if (!std::ranges::contains(RedirectOperators, peek().kind))
    {
        source = shownText(peek());
        take();
    }
    auto const symbol = peek();
    auto const written = source + shownText(symbol);
    auto const* const info = findRowIf(RedirectInfos, [&](RedirectInfo const& row) {
        return row.source == source && row.kind == symbol.kind;
    });
    checkProcessSubstitution();
    if (info == nullptr)
        fail(start,
             std::format("'{}' is only available at the prompt", written),
             "files have '<', '>', '>>', '2>', '2>>', '&>', '&>>' and '2>&1'");
    take();
    checkProcessSubstitution();
    auto redirect = Redirect { .kind = info != nullptr ? info->redirect : RedirectKind::Output,
                               .range = start,
                               .target = {} };
    if (redirect.kind == RedirectKind::ErrorsToOutput)
    {
        if (!at(Token::Identifier) || peek().hasSpaceBefore || peek().text != "1")
            fail(start,
                 std::format("'{}' without a '1' behind it is only available at the prompt", written),
                 "write 2>&1");
        take();
    }
    else
    {
        auto const isTarget = !isBoundary(peek()) && std::ranges::contains(ArgumentStarts, peek().kind)
                              && !(at(Token::Identifier) && peek().text.starts_with("..."));
        if (!isTarget && !isBoundary(peek()))
            static_cast<void>(failInvalidToken());
        if (!isTarget)
            failExpected(std::format("a file after '{}'", written));
        if (!_failed)
            redirect.target = parseCommandArgument();
    }
    redirect.range = spanFrom(start);
    return redirect;
}

/// Fails if a word in the command that a name gets as its value was probably meant to end it.
/// @param value The value.
void Parser::checkCommandInLet(Expr const& value)
{
    auto const* const command = std::get_if<CommandExpr>(&value.node);
    if (command == nullptr)
        return;
    for (auto const& stage: command->stages)
    {
        auto const* const program = std::get_if<ProgramStage>(&stage);
        if (program == nullptr)
            continue;
        auto const word = std::ranges::find_if(program->arguments, [](CommandArgument const& argument) {
            return argument.parts.size() == 1 && argument.parts[0].text == "in";
        });
        if (word != program->arguments.end())
            failConstructWord(word->range, "in");
    }
}

} // namespace endo::frontend::syntax
