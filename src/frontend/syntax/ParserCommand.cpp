// SPDX-License-Identifier: Apache-2.0
// Commands: `& program arguments | …`.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include <frontend/Utf8.hpp>
#include <frontend/syntax/CommandWord.hpp>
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

    /// The brackets that are no parts of words, unless a word has both of a pair.
    constexpr auto Closers = std::array { Token::BracketClose, Token::BraceClose, Token::FStringExprEnd };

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

    /// @return Whether a text is a name of a value.
    [[nodiscard]] bool isValueName(std::string_view text) noexcept
    {
        return !text.empty() && !isDigit(text.front()) && text.front() != '-' && isNameText(text);
    }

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

    /// @return Whether a part of a word is written without quotes.
    [[nodiscard]] bool isBare(WordPart const& part) noexcept
    {
        return !part.value;
    }

    /// @return Whether a `{` or `[` in a word has no counterpart in it.
    [[nodiscard]] bool hasOpenBracket(CommandArgument const& word) noexcept
    {
        auto const countOf = [&](char character) {
            auto count = std::ptrdiff_t { 0 };
            for (auto const& part: word.parts)
                count += std::ranges::count(part.text, character);
            return count;
        };
        return countOf('{') > countOf('}') || countOf('[') > countOf(']');
    }

    /// @return The same for all words of a command.
    [[nodiscard]] bool hasOpenBracket(CommandExpr const& command) noexcept
    {
        auto const isOpen = [](CommandArgument const& word) {
            return hasOpenBracket(word);
        };
        return std::ranges::any_of(command.stages, [&](Stage const& stage) {
            auto const* const program = std::get_if<ProgramStage>(&stage);
            return program != nullptr
                   && (isOpen(program->program) || std::ranges::any_of(program->arguments, isOpen)
                       || std::ranges::any_of(program->redirects, [&](Redirect const& redirect) {
                              return redirect.target && isOpen(*redirect.target);
                          }));
        });
    }

    /// Finds the end of a value that is written as in other shells: `"a b"`, `'a b'` or a bare word.
    /// @param text The source from the value on, up to the end of the line.
    /// @return The value as an expression, or `…` if that is not certain.
    [[nodiscard]] std::string valueExpression(std::string_view text)
    {
        constexpr auto Unknown = std::string_view { "…" };
        constexpr auto MaxLength = std::size_t { 60 };
        auto const isQuoted = text.starts_with('"') || text.starts_with('\'');
        auto const quote = isQuoted ? text.find(text.front(), 1) : std::string_view::npos;
        if (isQuoted && quote == std::string_view::npos)
            return std::string { Unknown };
        auto const value =
            text.substr(0, isQuoted ? quote + 1 : std::min(text.find_first_of(" \t"), text.size()));
        auto const rest = text.substr(value.size());
        auto const isWhole = rest.empty() || rest.starts_with(' ') || rest.starts_with('\t');
        // What is special in one of the notations would make the other one mean something else.
        auto const inside = isQuoted ? value.substr(1, value.size() - 2) : value;
        auto const isSpecial =
            inside.find_first_of(isQuoted ? "$`\\" : "$`\"'()|&;<>") != std::string_view::npos;
        if (!isWhole || value.size() > MaxLength || (isSpecial && !value.starts_with('\'')))
            return std::string { Unknown };
        if (isQuoted)
            return std::string { value };
        return value.contains('\\') ? std::format("'{}'", value) : std::format("\"{}\"", value);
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
    endCommand(command);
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
/// @param command The command.
void Parser::endCommand(CommandExpr const& command)
{
    if (_failed)
        return;
    checkComment();
    auto const& token = peek();
    auto const isCloser = std::ranges::contains(Closers, token.kind);
    // In a shell, the bracket would be a part of the word. On a line of its own it can only be another one.
    if (isCloser && !token.isFirstOnLine && hasOpenBracket(command))
        fail(token.range,
             std::format("{} ends the command, but a '{{' or '[' of the command is still open",
                         describe(token)),
             "put a word with such a bracket in quotes; in '{a,b}' and '[a-z]', no part can have quotes");
    else if (isCloser && _layout.surrounding == Surrounding::Statement)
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
    auto names = std::unordered_set<std::string> {};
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
        else if (!names.insert(field.name).second)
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
    checkProgramParts(stage.program);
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
             std::format("write & {{ {} = {} }} program",
                         variable,
                         valueExpression(_cursor.restOfLine(token.range).substr(variable.size() + 1))));
}

/// Fails if the name of a program can stand for several files, or for a home directory.
void Parser::checkProgramParts(CommandArgument const& program)
{
    auto const isPattern = [](WordPart const& part) {
        return part.kind == WordPartKind::Glob || part.kind == WordPartKind::Braces;
    };
    // Behind `~` has to stand a slash, and it starts the next part.
    auto const isHome = !program.parts.empty() && program.parts.front().kind == WordPartKind::Home
                        && (program.parts.size() == 1 || !program.parts.front().text.empty());
    if (!isHome && std::ranges::none_of(program.parts, isPattern))
        return;
    auto const& last = program.parts.back();
    auto name = std::string {};
    for (auto const& part: program.parts)
    {
        name += part.kind == WordPartKind::Home ? "~" : "";
        name += part.value ? "…" : part.text;
    }
    auto const isResult = last.kind == WordPartKind::Glob && last.text == "?" && program.parts.size() == 2
                          && program.parts.front().kind == WordPartKind::Text;
    fail(program.range,
         std::format("'{}' cannot be the name of a program", name),
         isResult ? std::format("to get what it prints, write (& {})?", program.parts.front().text)
                  : "write the name without patterns, a path from '/' or '~/', or put it in quotes");
}

/// Fails if a word ends with a comma that probably separates the command from what stands behind it.
/// @param word The word, which has just been read.
void Parser::checkComma(CommandArgument const& word)
{
    if (_failed || _layout.surrounding == Surrounding::Statement || word.parts.empty()
        || !isBare(word.parts.back()) || !word.parts.back().text.ends_with(','))
        return;
    auto range = word.parts.back().range;
    range.column = range.endColumn - 1;
    fail(range,
         "this ',' would be a part of the command",
         "put the command in parentheses, as in ((& a), 1), or the ',' in quotes if it belongs to an "
         "argument");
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
    checkComma(argument);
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
    checkWord(token, WordPosition::Start);
    argument.parts = splitWord(token.text, token.range, WordPosition::Start);
}

/// Reads a bare word or a string, and adds what it consists of.
/// @param parts The parts of the word so far.
void Parser::parseWordPart(std::vector<WordPart>& parts)
{
    if (at(Token::Identifier))
    {
        auto const position = parts.empty() ? WordPosition::Start : WordPosition::BehindString;
        checkBareWord(position);
        auto const token = peek();
        std::ranges::move(splitWord(token.text, token.range, position), std::back_inserter(parts));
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

/// Fails if a bare word contains something that a shell would read differently.
void Parser::checkWord(SyntaxToken const& token, WordPosition position)
{
    if (auto const mistake = findWordMistake(token.text, position))
        fail(token.range, std::string { mistake->message }, std::string { mistake->hint });
}

/// Fails if the current token, a bare word, contains something that means something else than it seems to.
/// @param position Where it stands in the argument.
void Parser::checkBareWord(WordPosition position)
{
    auto const& token = peek();
    auto const text = std::string_view { token.text };
    auto const range = token.range;
    if (_layout.ifColumn != NoColumn && std::ranges::contains(BranchWords, token.word))
        failConstructWord(range, text);

    checkWord(token, position);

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
