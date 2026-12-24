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
#include <frontend/catalogue/ForeignCommands.hpp>
#include <frontend/syntax/CommandWord.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/PromptText.hpp>
#include <frontend/syntax/ShellText.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// @param rest What stands behind `alias`, such as `ll='ls -la'`.
    /// @return How to define that in Endo; empty if it is more than a program with arguments.
    [[nodiscard]] std::string aliasHint(std::string_view rest)
    {
        rest = withoutBlanksBehind(withoutBlanks(rest));
        auto const name = simpleName(rest);
        if (name.empty() || !rest.substr(name.size()).starts_with('='))
            return {};
        auto command = rest.substr(name.size() + 1);
        if (command.size() > 1 && std::string_view { "'\"" }.contains(command.front())
            && command.find(command.front(), 1) == command.size() - 1)
            command = command.substr(1, command.size() - 2);
        if (command.empty() || command.size() > MaxRepeatedCode
            || command.find_first_of("'\"$`\\|&;<>(){}") != std::string_view::npos)
            return {};
        auto const code = std::format("let {} ...args = & {} ...args", name, command);
        return isCode(code) ? std::format("write {}", code) : std::string {};
    }

    /// The tokens that start a word or a value.
    constexpr auto ArgumentStarts = std::array {
        Token::Identifier, Token::String, Token::DblQuoteStart, Token::FStringStart, Token::RndOpen
    };

    /// The brackets that are no parts of words, unless a word has both of a pair.
    constexpr auto Closers = std::array { Token::BracketClose, Token::BraceClose, Token::FStringExprEnd };

    /// The tokens of redirects.
    constexpr auto RedirectOperators =
        std::array { Token::Greater, Token::GreaterGreater, Token::GreaterAmp, Token::Less };

    /// The operators of here-documents and here-strings, which only the prompt has.
    constexpr auto HereOperators = std::array { Token::LessLess, Token::LessLessDash, Token::LessLessLess };

    /// How a redirect is written: its operator, and what touches it.
    struct RedirectInfo
    {
        std::string_view source;         ///< What stands in front of it: `2`, `&` or nothing.
        Token kind;                      ///< The operator.
        RedirectKind redirect;           ///< What it does.
        std::string_view channel;        ///< The number behind it; empty if a file follows.
        Dialect dialect = Dialect::File; ///< Prompt if files do not have it.
    };

    constexpr auto RedirectInfos = std::array {
        RedirectInfo { .source = "", .kind = Token::Less, .redirect = RedirectKind::Input },
        RedirectInfo { .source = "", .kind = Token::Greater, .redirect = RedirectKind::Output },
        RedirectInfo { .source = "", .kind = Token::GreaterGreater, .redirect = RedirectKind::AppendOutput },
        RedirectInfo { .source = "2", .kind = Token::Greater, .redirect = RedirectKind::Errors },
        RedirectInfo { .source = "2", .kind = Token::GreaterGreater, .redirect = RedirectKind::AppendErrors },
        RedirectInfo { .source = "&", .kind = Token::Greater, .redirect = RedirectKind::Both },
        RedirectInfo { .source = "&", .kind = Token::GreaterGreater, .redirect = RedirectKind::AppendBoth },
        RedirectInfo { .source = "2",
                       .kind = Token::GreaterAmp,
                       .redirect = RedirectKind::ErrorsToOutput,
                       .channel = "1" },
        RedirectInfo { .source = "",
                       .kind = Token::GreaterAmp,
                       .redirect = RedirectKind::OutputToErrors,
                       .channel = "2",
                       .dialect = Dialect::Prompt },
        RedirectInfo { .source = "1",
                       .kind = Token::GreaterAmp,
                       .redirect = RedirectKind::OutputToErrors,
                       .channel = "2",
                       .dialect = Dialect::Prompt },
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
                         .message = "'!' does not negate a command",
                         .hint = "compare the result of (& cmd) instead" },
        ForeignProgram { .name = "[",
                         .message = "'[' is not available in files",
                         .hint = "write a condition, such as: if File.exists path then" },
        ForeignProgram { .name = "[[",
                         .message = "'[[' is not available in files",
                         .hint = "write a condition, such as: if File.exists path then" },
    };

    /// The characters that single quotes around a word would change or could not hold, and the blanks and
    /// line ends that only stand in a word behind a `\`.
    constexpr auto QuotableMeanings = std::string_view { "~*?[]{}'\"$`|&;<>()# \t\n" };

    /// What a warning says if a program behind a `|` has the name of a function of the user. In the texts,
    /// `{}` stands for the name.
    struct FunctionAsProgram
    {
        WordKind kind;            ///< What the name is.
        std::string_view message; ///< What happens.
        std::string_view hint;    ///< What to write.
        std::string_view called;  ///< The hint if arguments follow.
    };

    constexpr auto MeansProgram =
        std::string_view { "if you mean the program, write '&' in front of the command" };
    constexpr auto ReadsNothing =
        std::string_view { "it reads no input; if you mean the program, write '&' in front of the command" };
    constexpr auto RunsProgram = std::string_view { "'{}' is a function, but this runs the program '{}'" };

    constexpr auto FunctionsAsPrograms = std::to_array<FunctionAsProgram>({
        { .kind = WordKind::Function,
          .message = RunsProgram,
          .hint = "write | ({})",
          .called = "write | ({} …)" },
        { .kind = WordKind::UnitFunction,
          .message = RunsProgram,
          .hint = ReadsNothing,
          .called = ReadsNothing },
        { .kind = WordKind::VariadicFunction,
          .message = "a function with '...rest' is not used behind a '|'; this runs the program '{}'",
          .hint = MeansProgram,
          .called = MeansProgram },
    });

    /// The built-in commands whose arguments are exactly one word each.
    constexpr auto OneWordCommands = std::to_array<std::string_view>({ ".", "cd", "source" });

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

    /// @return How the name of a program is written.
    [[nodiscard]] ProgramKind kindOf(CommandArgument const& program) noexcept
    {
        if (program.isQuoted())
            return ProgramKind::Quoted;
        auto const isExpansion = [](WordPart const& part) {
            return part.kind == WordPartKind::Expansion;
        };
        auto const isPath = [](WordPart const& part) {
            return part.kind == WordPartKind::Home || part.text.find_first_of(R"(/\)") != std::string::npos;
        };
        if (std::ranges::any_of(program.parts, isPath))
            return ProgramKind::Path;
        // What it is shows only when it runs, and only an external program can be found then.
        return std::ranges::any_of(program.parts, isExpansion) ? ProgramKind::Quoted : ProgramKind::Name;
    }
} // namespace

/// @return Whether a word of a command or a value starts with a token.
bool Parser::startsWord(SyntaxToken const& token) const noexcept
{
    return std::ranges::contains(ArgumentStarts, token.kind)
           || (_dialect == Dialect::Prompt && std::ranges::contains(ExpansionStarts, token.kind));
}

/// Reads a command that is an operand. The current token is the `&`.
ExprPtr Parser::parseCommand()
{
    auto const start = peek().range;
    if (_layout.place == Place::Head)
    {
        fail(start,
             "a command in the head of an 'if', 'while', 'for' or 'match' needs parentheses",
             "put the command in parentheses: (& …)");
        return errorExpr();
    }
    auto command = readCommand();
    return make<Expr>(spanFrom(start), std::move(command));
}

/// Reads a command. The current token is the `&`.
CommandExpr Parser::readCommand()
{
    auto const nesting = Nesting { *this };

    auto command = CommandExpr {};
    auto opener = std::string_view { "&" };
    // What stands behind the `&` decides how it is read.
    checkComment(_cursor.next());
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
    return readStages(std::move(command), opener);
}

/// Reads the stages of a command, from the current token on.
/// @param command What has been read of it: its variables.
/// @param opener What stands in front of the first stage, for messages; empty at the start of a line.
CommandExpr Parser::readStages(CommandExpr command, std::string_view opener)
{
    command.stages.emplace_back(parseProgramStage(opener));
    while (at(Token::Pipe) && !isBoundary(peek()))
    {
        take();
        continueLine();
        if (at(Token::RndOpen) && !isBoundary(peek()))
        {
            command.stages.emplace_back(parseFunctionStage());
        }
        else
        {
            auto stage = parseProgramStage("|");
            // Whoever writes `&` means programs.
            if (opener.empty() || opener == "$(")
                warnOfFunction(stage);
            command.stages.emplace_back(std::move(stage));
        }
    }
    endCommand(command);
    takeHereInput(command);
    return command;
}

/// Warns if a program behind a `|` has the name of a function of the user, or of one whose definition had a
/// mistake. For names of the library there is no warning, since many programs have the same.
void Parser::warnOfFunction(ProgramStage const& stage)
{
    if (_failed || _scope == nullptr || stage.kind != ProgramKind::Name || stage.program.parts.size() != 1)
        return;
    auto const& name = stage.program.parts.front().text;
    if (auto const why = _scope->whyUndefined(name); !why.empty())
        _diagnostics.warning(stage.program.range,
                             std::format("{}; this runs the program '{}'", undefinedMessage(name, why), name),
                             std::string { MeansProgram });
    auto const meaning = _scope->meaningOf(name);
    auto const* const row = findRow(FunctionsAsPrograms, meaning.kind, &FunctionAsProgram::kind);
    if (row != nullptr && meaning.origin == WordOrigin::User)
        _diagnostics.warning(stage.program.range,
                             filled(row->message, name),
                             filled(stage.arguments.empty() ? row->hint : row->called, name));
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
    checkSubstitutionEnd();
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
    else if (!endsPartOfLine())
        checkCommandToken(command);
    leaveCommand();
}

/// Reads the source behind the last word of a command as an expression.
void Parser::leaveCommand()
{
    if (_failed)
        return;
    _cursor.endCommand();
    readFirst();
}

/// Fails if a comment in a command was probably meant as a path. Each token of a command is checked when it
/// becomes the current one, so no place that reads a word can forget it.
/// @param token The token behind the comment.
void Parser::checkComment(SyntaxToken const& token)
{
    auto const& comment = token.pathBefore;
    if (!comment)
        return;
    // On a line of its own, a comment that is not further right than the command does not belong to it.
    if (comment->layoutColumn == 0 || comment->layoutColumn > _environmentColumn.value_or(_layout.column))
        fail(comment->range,
             "'//' starts a comment",
             "put a path that starts with it in quotes, or a space behind the '//'");
}

/// `{ NAME = value; NAME = value }`
std::vector<EnvBinding> Parser::parseEnvironment()
{
    auto const opening = Opening { .text = "{", .range = peek().range };
    auto const outside = std::exchange(_environmentColumn, _layout.column);
    take();
    auto fields = parseFields(opening);
    _environmentColumn = outside;
    auto bindings = std::vector<EnvBinding> {};
    auto names = std::unordered_set<std::string> {};
    for (auto& field: fields)
    {
        if (!isVariableName(field.name))
            fail(field.range,
                 std::format("'{}' is not the name of an environment variable", field.name),
                 "it consists of letters, digits and '_', and does not start with a digit");
        else if (field.form == FieldForm::Bare)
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
    auto const isMissing = isBoundary(peek()) || !startsWord(peek());
    if (at(Token::Ampersand) && !isBoundary(peek()))
        fail(peek().range, "only the first stage of a pipeline has a '&'", "remove this one");
    else if (isMissing && !isBoundary(peek()) && failForeignPart(CommandPart::Program, start))
        return stage;
    else if (isMissing && opener == "|")
        failExpected("a command after '|'");
    else if (isMissing)
        failIncurably(opener.empty() ? std::string { "a command" }
                                     : std::format("a command after '{}'", opener));
    checkProgramName();
    if (_failed)
        return stage;

    stage.program = parseCommandArgument(CommandPart::Program);
    if (stage.program.kind != ArgumentKind::Word)
        fail(stage.program.range,
             "the name of a program cannot be a value",
             R"(write "name", $"{value}", or use the function 'exec')");
    checkProgramParts(stage.program);
    noteNameChange(stage.program);
    stage.kind = kindOf(stage.program);
    parseWords(stage);
    if (auto const* const builtin = builtinOf(stage);
        builtin != nullptr && std::ranges::contains(OneWordCommands, builtin->name))
        for (auto& argument: stage.arguments)
            makeOneWord(argument, builtin->name);
    stage.range = spanFrom(start);
    return stage;
}

/// Reads the arguments and redirects of a program.
/// @param stage Receives them.
void Parser::parseWords(ProgramStage& stage)
{
    while (!_failed && !isBoundary(peek()))
    {
        if (startsRedirect())
            stage.redirects.push_back(parseRedirect());
        else if (startsWord(peek()))
            stage.arguments.push_back(parseCommandArgument(CommandPart::Argument));
        else
            break;
    }
}

/// Fails if the current token is the name of a program that means something else in other shells.
void Parser::checkProgramName()
{
    auto const& token = peek();
    if (!at(Token::Identifier))
        return;
    auto const text = std::string_view { token.text };
    auto const variable = text.substr(0, std::min(text.find('='), text.size()));
    // Files have a message of their own for the commands of the prompt.
    auto const isOfPrompt = _dialect != Dialect::Prompt && findBuiltinCommand(token.text) != nullptr;
    if ((!isOfPrompt && failForeignCommand()) || (_layout.closer == ')' && failShellCommand(token)))
        return;
    // `& !ok` is as wrong as `& ! ok`.
    auto const program = _dialect == Dialect::Prompt && text.starts_with('!') ? text.substr(0, 1) : text;
    if (auto const* const foreign = findRow(ForeignPrograms, program, &ForeignProgram::name))
        fail(token.range, forDialect(std::string { foreign->message }), std::string { foreign->hint });
    else if (variable.size() != text.size() && isVariableName(variable))
        fail(token.range,
             "a variable for a command stands in braces",
             assignmentHint(variable, _cursor.restOfLine(token.range).substr(variable.size() + 1)));
}

/// Fails if the current token is a built-in command of another shell. At the prompt, a name of the user comes
/// first.
/// @return Whether it did.
bool Parser::failForeignCommand()
{
    auto const& token = peek();
    auto const* const foreign = findForeignCommand(token.text);
    if (foreign == nullptr)
        return false;
    if (_dialect == Dialect::Prompt && _scope->meaningOf(token.text).origin == WordOrigin::User)
        return false;
    auto rest = _cursor.restOfLine(token.range).substr(token.text.size());
    // The first argument that is no option is what the hint talks about.
    auto argument = std::string_view {};
    while (argument.empty() && !(rest = withoutBlanks(rest)).empty() && !endsPart(rest))
    {
        auto const word = wordOf(rest);
        if (word.empty())
            break;
        if (!word.starts_with('-'))
            argument = word;
        rest.remove_prefix(word.size());
    }
    // `exec` alone replaces nothing.
    if (foreign->name == "exec" && argument.empty())
        return false;
    if (foreign->name == "alias")
        if (auto hint = aliasHint(_cursor.restOfLine(token.range).substr(token.text.size())); !hint.empty())
        {
            fail(token.range, filled(ForeignCommandMessage, foreign->name), std::move(hint));
            return true;
        }
    auto const fallback = foreign->name == "help" ? std::string_view { "cmd" } : std::string_view { "x" };
    fail(token.range,
         filled(ForeignCommandMessage, foreign->name),
         filled(_dialect == Dialect::Prompt ? foreign->hint : foreign->hintInFile,
                argument.empty() ? fallback : shownCode(argument)));
    return true;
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
    auto const result =
        isResult ? std::format("(& {})?", shownCode(program.parts.front().text)) : std::string {};
    // A `,` or `!` is no program there.
    auto const isCommand = isResult && isCode(result);
    fail(program.range,
         std::format("'{}' cannot be the name of a program", name),
         isCommand ? std::format("to get what it prints, write {}", result)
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
    auto const isEnd = isBoundary(peek()) || at(Token::Pipe) || !(startsWord(peek()) || startsRedirect());
    if (!isEnd)
        fail(peek().range,
             "a function in a pipeline has no arguments and redirects of its own",
             "write the arguments into the parentheses: (f x)");
    return { .range = spanFrom(start), .function = std::move(function) };
}

/// Reads `(expr)`.
ExprPtr Parser::parseCommandValue()
{
    if (_cursor.restOfLine(peek().range).starts_with("(*"))
        fail(peek().range,
             "'(*' starts neither a value nor a comment in a command",
             "write a pattern without the parentheses, or put the text in quotes");
    _cursor.setMode(ReadMode::Expression);
    auto value = parseParen();
    returnToCommand();
    return value;
}

/// Reads an argument, the name of a program or the target of a redirect.
/// @param part Which of them it is.
CommandArgument Parser::parseCommandArgument(CommandPart part)
{
    auto const start = peek().range;
    auto argument =
        CommandArgument { .kind = ArgumentKind::Word, .range = start, .parts = {}, .value = nullptr };
    auto const isTouched = [this] {
        return !peek().hasSpaceBefore && startsWord(peek());
    };
    if (at(Token::Identifier) && peek().text.starts_with("..."))
    {
        parseSplat(argument, part);
        while (_dialect == Dialect::Prompt && argument.kind == ArgumentKind::Word && isTouched()
               && !at(Token::RndOpen))
            parseWordPart(argument.parts, part);
    }
    else if (at(Token::RndOpen))
    {
        argument.kind = ArgumentKind::Value;
        argument.value = parseCommandValue();
    }
    else
    {
        auto const kind = peek().kind;
        auto const name = startsExpansion() ? peek().text : std::string {};
        do
            parseWordPart(argument.parts, part);
        while (isTouched() && !at(Token::RndOpen));
        if (part == CommandPart::Argument && argument.parts.size() == 1 && !isTouched())
            divideExpansion(argument, kind, name);
    }
    checkBlankInDrivePath(argument);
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
    guardPath(argument);
    checkAddress(argument.range);
    checkComma(argument);
    return argument;
}

/// Reads `...name` or `...(expr)`. Three dots in front of something else, as in `.../x`, are a word like
/// others.
void Parser::parseSplat(CommandArgument& argument, CommandPart part)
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
    checkWord(token, WordPosition::Start, token.range, part);
    argument.parts = partsOf(token, WordPosition::Start);
}

/// Reads a bare word or a string, and adds what it consists of.
/// @param parts The parts of the word so far.
/// @param role What the word is to the command.
void Parser::parseWordPart(std::vector<WordPart>& parts, CommandPart role)
{
    if (at(Token::Identifier))
    {
        auto const position = parts.empty() ? WordPosition::Start : WordPosition::BehindString;
        checkBareWord(position, parts.empty() ? peek().range : parts.front().range, role);
        auto const token = peek();
        std::ranges::move(partsOf(token, position), std::back_inserter(parts));
        take();
        return;
    }
    if (startsExpansion())
    {
        parts.push_back(parseExpansion());
        return;
    }
    auto part =
        WordPart { .kind = WordPartKind::Quoted, .range = peek().range, .text = {}, .value = nullptr };
    if (at(Token::String))
    {
        part.value = parseSingleQuoted();
    }
    else if (at(Token::DblQuoteStart) && _dialect == Dialect::Prompt)
    {
        part.value = parseExpanded(ExpansionPlace::DoubleQuotes);
        if (std::holds_alternative<Interpolation>(part.value->node))
            part.kind = WordPartKind::Interpolated;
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

/// Fails because of a `\` in a word of the prompt that takes no meaning away. At the end of the text, it
/// continues the command in a line that is still missing.
/// @param word The word.
/// @param position Where it stands in the argument.
/// @param part What the argument is.
/// @param mistake What is wrong.
void Parser::failEscape(SyntaxToken const& word,
                        WordPosition position,
                        CommandPart part,
                        WordMistake const& mistake)
{
    if (_failed)
        return;
    auto const text = std::string_view { word.text };
    auto const end = SourceRange { .line = word.range.endLine,
                                   .column = word.range.endColumn,
                                   .endLine = word.range.endLine,
                                   .endColumn = word.range.endColumn };
    auto const isAtEnd = text.ends_with('\\') && end.line == _cursor.lineCount() && _cursor.isSpaceAt(end);
    if (isAtEnd && !findWordMistake(text.substr(0, text.size() - 1), position, _dialect))
    {
        _isIncomplete = true;
        fail(end, "the '\\' at the end continues the command, but there is no further line");
        return;
    }
    auto const program = text.substr(text.starts_with('\\') ? 1 : 0);
    auto hint = std::string { mistake.hint };
    if (part == CommandPart::Program && program.size() < text.size() && isNameText(program))
        hint = std::format("write & {} for the program of this name", shownCode(program));
    else if (text.find_first_of(QuotableMeanings) == std::string_view::npos)
        hint = std::format("write '{}' if the '\\' is a part of it, or leave the '\\' out", shownCode(text));
    fail(word.range, std::string { mistake.message }, std::move(hint));
}

/// Divides a bare word into its parts.
/// @param word The word.
/// @param position Where it stands in the argument.
std::vector<WordPart> Parser::partsOf(SyntaxToken const& word, WordPosition position)
{
    auto parts = splitWord(word.text, word.range, position, _dialect);
    for (auto& part: parts)
        if (part.kind == WordPartKind::Quoted)
            part.value = make<Expr>(part.range, StringLit { .value = std::exchange(part.text, {}) });
    return parts;
}

/// Fails if the current token, a bare word, contains something that means something else than it seems to.
/// @param position Where it stands in the argument.
/// @param start Where the argument starts.
/// @param part What the argument is.
void Parser::checkBareWord(WordPosition position, SourceRange const& start, CommandPart part)
{
    auto const& token = peek();
    auto const text = std::string_view { token.text };
    auto const range = token.range;
    if (_layout.ifColumn != NoColumn && std::ranges::contains(BranchWords, token.word))
        failConstructWord(range, text);

    checkWord(token, position, start, part);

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
    if (_dialect == Dialect::Prompt && std::ranges::contains(HereOperators, peek().kind))
        return true;
    if (std::ranges::contains(RedirectOperators, peek().kind))
        return true;
    auto const isNumber = at(Token::Identifier) && std::ranges::all_of(peek().text, isDigit);
    if (!isNumber && !at(Token::Ampersand))
        return false;
    auto const& next = _cursor.next();
    auto const isHere = _dialect == Dialect::Prompt && std::ranges::contains(HereOperators, next.kind);
    return !next.hasSpaceBefore && (isHere || std::ranges::contains(RedirectOperators, next.kind));
}

/// Fails if a redirect touches a parenthesis, as in `<(command)`.
void Parser::checkProcessSubstitution()
{
    if (std::ranges::contains(RedirectOperators, peek().kind) && _cursor.next().kind == Token::RndOpen
        && !_cursor.next().hasSpaceBefore)
        fail(peek().range,
             std::format("'{}(…)' is not available yet", shownText(peek())),
             "write the text to a file and name it; put a space before the '(' if its value is the name of "
             "a file");
}

/// In a path from a drive, `\` separates folders, so one in front of a blank does not join two words, as it
/// does elsewhere at the prompt: `rm -r C:\My\ Docs` would remove another folder.
/// @param argument What was read last.
void Parser::checkBlankInDrivePath(CommandArgument const& argument)
{
    if (_dialect != Dialect::Prompt || argument.kind != ArgumentKind::Word || argument.parts.empty())
        return;
    auto const& front = argument.parts.front().text;
    auto const& back = argument.parts.back().text;
    // Nobody means `C: a` by `C:\ a`: there the `\` belongs to the root of the drive.
    constexpr auto RootLength = std::string_view { R"(C:\)" }.size();
    if (!isWindowsPath(front) || (argument.parts.size() == 1 && back.size() == RootLength)
        || !back.ends_with('\\') || !peek().hasSpaceBefore || !startsWord(peek())
        || peek().range.line != argument.range.endLine)
        return;
    auto path = std::string {};
    for (auto const& part: argument.parts)
        path += part.text;
    fail(peek().range,
         "in a path from a drive, a '\\' in front of a blank does not join the words",
         std::format("write '{} {}' for one path, or drop the last '\\'",
                     path.substr(0, path.size() - 1),
                     peek().text));
}

/// Reads a redirect.
Redirect Parser::parseRedirect()
{
    if (_dialect == Dialect::Prompt && std::ranges::contains(HereOperators, peek().kind))
        return parseHereRedirect();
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
        return row.source == source && row.kind == symbol.kind
               && (row.dialect == Dialect::File || _dialect == Dialect::Prompt);
    });
    checkProcessSubstitution();
    if (info == nullptr)
        failRedirect(start, written, source, symbol.kind);
    take();
    checkProcessSubstitution();
    auto redirect = Redirect { .kind = info != nullptr ? info->redirect : RedirectKind::Output,
                               .range = start,
                               .target = {} };
    if (info != nullptr && !info->channel.empty())
    {
        if (!at(Token::Identifier) || peek().hasSpaceBefore || peek().text != info->channel)
            fail(start,
                 std::format("'{}' without a '{}' behind it is not possible: there are no other channels",
                             written,
                             info->channel),
                 std::format("write {}{}, or 2>/dev/null to drop the errors", written, info->channel));
        take();
    }
    else if (at(Token::EndOfInput) || peek().range.line != symbol.range.line)
    {
        // A word of the next line could be meant as an argument, and the file would be overwritten.
        fail(spanFrom(start),
             std::format("'{}' has no file behind it", written),
             "write the file on the same line, in quotes if its name starts with '#' or '//'");
    }
    else
    {
        auto const isTarget =
            startsWord(peek()) && !(at(Token::Identifier) && peek().text.starts_with("..."));
        if (!isTarget)
            static_cast<void>(failForeignPart(CommandPart::Target, peek().range));
        if (!isTarget)
            failIncurably(std::format("a file after '{}'", written));
        if (!_failed)
            redirect.target = parseCommandArgument(CommandPart::Target);
    }
    redirect.range = spanFrom(start);
    return redirect;
}

/// Fails because of a redirect that files do not have. `>&2` is the one that the prompt has; other channels
/// do not exist.
/// @param start Where the redirect starts.
/// @param written How it is written.
/// @param source What touches the operator on the left.
/// @param symbol The operator.
void Parser::failRedirect(SourceRange const& start,
                          std::string const& written,
                          std::string_view source,
                          Token symbol)
{
    auto const& behind = _cursor.next();
    if (std::ranges::contains(HereOperators, symbol))
        fail(start,
             std::format("'{}' is not available: there are no other channels", written),
             std::format("write {} without '{}' in front of it", written.substr(source.size()), source));
    else if (symbol == Token::GreaterAmp && (source.empty() || source == "1") && behind.text == "2")
        fail(start,
             std::format("'{}' is only available at the prompt", written),
             "files have '<', '>', '>>', '2>', '2>>', '&>', '&>>' and '2>&1'");
    else
        fail(start,
             std::format("'{}' is not available: there are no other channels", written),
             "write 2>/dev/null to drop the errors; files have '<', '>', '>>', '2>', '&>' and '2>&1'");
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
