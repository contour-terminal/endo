// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/syntax/HereDocument.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/PromptLine.hpp>
#include <frontend/syntax/PromptOperand.hpp>
#include <frontend/syntax/PromptStart.hpp>
#include <frontend/syntax/PromptStartHints.hpp>
#include <frontend/syntax/PromptText.hpp>
#include <frontend/syntax/ShellText.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

/// How a part is read, given what it starts with.
struct Parser::PartRule
{
    StartKind kind;                      ///< What it starts with.
    Item (Parser::*parse)();             ///< Reads it; null if it is not supported yet.
    PartRole role = PartRole::Value;     ///< What it is, unless it is a statement.
    Division division = Division::Never; ///< Which `&&` and `||` end it.
    uint32_t column = NoColumn; ///< A line that starts here or further left ends it; 0 stands for the
                                ///< column in which it starts.
};

namespace
{
    /// What stands between two parts.
    struct Separator
    {
        Token kind;        ///< The token.
        Joiner joiner;     ///< When the part behind it runs.
        Deciding deciding; ///< Whether the part in front of it decides that.
    };

    constexpr auto Separators = std::to_array<Separator>({
        { .kind = Token::Semicolon, .joiner = Joiner::Always, .deciding = Deciding::No },
        { .kind = Token::AmpAmp, .joiner = Joiner::IfSucceeded, .deciding = Deciding::Yes },
        { .kind = Token::PipePipe, .joiner = Joiner::IfFailed, .deciding = Deciding::Yes },
        // Only behind a command; parsePart() has seen to that. On a line of its own it starts one.
        { .kind = Token::Ampersand, .joiner = Joiner::Always, .deciding = Deciding::No },
    });

    /// The tokens that need something in front of them.
    constexpr auto Continuations = std::to_array<Token>({ Token::Semicolon,
                                                          Token::DblSemicolon,
                                                          Token::AmpAmp,
                                                          Token::PipePipe,
                                                          Token::Pipe,
                                                          Token::ForwardPipe });

    /// What the text behind a `&&` or `||` starts with if that divides the line.
    constexpr auto DividingKinds = std::to_array<StartKind>({ StartKind::Command,
                                                              StartKind::StructuredList,
                                                              StartKind::Variables,
                                                              StartKind::Export,
                                                              StartKind::Exit,
                                                              StartKind::Truth,
                                                              StartKind::Ambiguous });

    /// The same for functions of the user that are called like commands. They do not divide the value of a
    /// definition or assignment: `let ok = x > 3 && check` would define `ok` without `check`.
    constexpr auto DividingCalls = std::to_array<StartKind>({ StartKind::UnitCall, StartKind::VariadicCall });

    /// The characters that the function `ls` does not take as they are.
    constexpr auto PatternCharacters = std::string_view { "*?[]\\" };

    /// The commands that can change which names are in scope.
    constexpr auto NameChangers = std::to_array<std::string_view>({ "cd", "source", ".", "dirconfig" });

    /// @param line A line without blanks at its start.
    /// @return Whether it consists of one `(* … *)`.
    [[nodiscard]] bool isBlockComment(std::string_view line) noexcept
    {
        constexpr auto End = std::string_view { "*)" };
        auto const text = line.substr(0, line.find_last_not_of(Blanks) + 1);
        return text.starts_with("(*") && text.ends_with(End)
               && text.find(End, End.size()) == text.size() - End.size();
    }

    /// @return Whether an argument is exactly one text. A pattern can be several, and a text that is known
    /// only
    ///         when the command runs can be none.
    [[nodiscard]] bool isText(CommandArgument const& argument) noexcept
    {
        auto const isPlain = [](WordPart const& part) {
            return part.kind != WordPartKind::Glob && part.kind != WordPartKind::Braces;
        };
        auto const isExpansion =
            argument.parts.size() == 1 && argument.parts.front().kind == WordPartKind::Expansion;
        return argument.kind != ArgumentKind::Splat && !isExpansion
               && std::ranges::all_of(argument.parts, isPlain);
    }

    /// @return Whether an operand of `ls` is a text that the function takes as the name of one folder.
    [[nodiscard]] bool isPlainName(Expr const& operand)
    {
        auto const* const text = std::get_if<StringLit>(&operand.node);
        return text != nullptr && text->value.find_first_of(PatternCharacters) == std::string::npos;
    }

    /// `ls` or `ps` without an argument, where the value of a definition is expected.
    struct ListFunction
    {
        Expr const* expr = nullptr;       ///< The name.
        ListCommand const* row = nullptr; ///< The function; null if the value is something else.
        bool isResult {};                 ///< Whether it is what a function gives.
    };

    /// @param value The value of a definition, or the body of a function.
    /// @return The first `ls` or `ps` that it can end with.
    [[nodiscard]] ListFunction listFunctionAtEnd(Expr const& value)
    {
        auto isResult = false;
        auto pending = std::vector<Expr const*> { &value };
        auto const addArms = [&](std::vector<Arm> const& arms) {
            for (auto const& arm: arms)
                pending.push_back(arm.body.get());
        };
        while (!pending.empty())
        {
            auto const* const expr = pending.back();
            pending.pop_back();
            if (expr == nullptr)
                continue;
            auto const& node = expr->node;
            if (auto const* const name = std::get_if<Name>(&node))
            {
                if (auto const* const row =
                        findRow(ListCommands, std::string_view { name->name }, &ListCommand::name))
                    return { .expr = expr, .row = row, .isResult = isResult };
            }
            else if (auto const* const paren = std::get_if<Paren>(&node))
            {
                pending.push_back(paren->inner.get());
            }
            else if (auto const* const lambda = std::get_if<Lambda>(&node))
            {
                isResult = true;
                pending.push_back(lambda->body.get());
            }
            else if (auto const* const letIn = std::get_if<LetIn>(&node))
            {
                pending.push_back(letIn->body.get());
            }
            else if (auto const* const block = std::get_if<Block>(&node))
            {
                if (!block->statements.empty())
                    if (auto const* const last = std::get_if<ExprStmt>(&block->statements.back()->node))
                        pending.push_back(last->expr.get());
            }
            else if (auto const* const choice = std::get_if<If>(&node))
            {
                pending.push_back(choice->otherwise.get());
                for (auto const& branch: choice->branches)
                    pending.push_back(branch.body.get());
            }
            else if (auto const* const match = std::get_if<Match>(&node))
            {
                addArms(match->arms);
            }
            else if (auto const* const attempt = std::get_if<TryWith>(&node))
            {
                pending.push_back(attempt->body.get());
                addArms(attempt->arms);
            }
            else if (auto const* const guarded = std::get_if<TryFinally>(&node))
            {
                pending.push_back(guarded->body.get());
            }
        }
        return {};
    }

    /// @param command `ls`, `ls folder` or `ps`.
    /// @return How to write the call of the function, in parentheses.
    [[nodiscard]] std::string listCallText(std::string_view command)
    {
        auto const word = wordOf(command);
        if (!findRow(ListCommands, word, &ListCommand::name)->takesFolder)
            return std::format("({} ())", word);
        auto const operand = withoutBlanks(command.substr(word.size()));
        auto folder = std::string { operand };
        // These mean something else in the strings of an expression, or cannot stand in one.
        if (operand.find_first_of("~$\\`") != std::string_view::npos)
            folder = operand.starts_with('\'') ? folder : "folder";
        else if (operand.empty())
            folder = "\".\"";
        else if (!startsWithString(operand) && !operand.starts_with('('))
            folder = quotedText(operand);
        else if (startsWithString(operand)
                 && operand.find_first_of(PatternCharacters) != std::string_view::npos)
            folder = std::format("(Command.quote {})", operand);
        return std::format("({} {})", word, shownCode(folder));
    }

    [[nodiscard]] bool isAssignment(Expr const& expr) noexcept
    {
        auto const* const binary = std::get_if<Binary>(&expr.node);
        return binary != nullptr && binary->op == BinaryOp::Assign;
    }
} // namespace

Parser::PartRule const& Parser::partRuleOf(StartKind kind) noexcept
{
    static constexpr auto Rules = std::to_array<PartRule>({
        { .kind = StartKind::Construct,
          .parse = &Parser::parseItem,
          .division = Division::BeforeCommands,
          .column = 0 },
        { .kind = StartKind::Command, .parse = &Parser::parseBareCommand, .division = Division::Always },
        { .kind = StartKind::StructuredList,
          .parse = &Parser::parseStructuredList,
          .division = Division::Always },
        { .kind = StartKind::UnitCall, .parse = &Parser::parseUnitCall, .division = Division::BeforeParts },
        { .kind = StartKind::Truth,
          .parse = &Parser::parseBareValue,
          .role = PartRole::Truth,
          .division = Division::Always },
        { .kind = StartKind::VariadicCall,
          .parse = &Parser::parseVariadicCall,
          .division = Division::Always },
        { .kind = StartKind::Variables, .parse = &Parser::parseVariables, .division = Division::Always },
        { .kind = StartKind::Export, .parse = &Parser::parseExport, .division = Division::Always },
        { .kind = StartKind::Exit, .parse = &Parser::parseExit, .division = Division::Always },
        { .kind = StartKind::Assignment,
          .parse = &Parser::parseBareValue,
          .division = Division::BeforeCommands },
        // Everything else is an expression.
        { .kind = StartKind::Value, .parse = &Parser::parseBareValue, .division = Division::BeforeParts },
    });
    auto const* const rule = findRow(Rules, kind, &PartRule::kind);
    return rule != nullptr ? *rule : Rules.back();
}

ParsedLine Parser::parseLine(Joiner joiner)
{
    return parseParts(joiner, PartCount::All).line;
}

FirstPart Parser::parseFirstPart(Joiner joiner, uint32_t freeLine)
{
    _cursor.skipLines(freeLine);
    return parseParts(joiner, PartCount::One);
}

/// Reads the parts of a line.
/// @param joiner The joiner of the first one.
/// @param count How many to read.
/// @return The parts, and where the next one starts if it was not read.
FirstPart Parser::parseParts(Joiner joiner, PartCount count)
{
    auto result = FirstPart {};
    auto& line = result.line;
    readFirst();
    startPart();
    // Behind `&&` and `||`, a part has to follow.
    while (!at(Token::EndOfInput) || joiner != Joiner::Always)
    {
        if (count == PartCount::One && !line.parts.empty())
        {
            result.next = PartStart { .place = peek().range, .joiner = joiner };
            line.tokens = std::move(_taken);
            line.hereLines = _cursor.hereLines();
            return result;
        }
        auto const firstToken = _taken.size();
        auto& part = line.parts.emplace_back(parsePart(std::exchange(joiner, Joiner::Always)));
        refuseHereOperators(firstToken);
        if (_lastError)
            break;
        auto const* const separator = findRow(Separators, peek().kind, &Separator::kind);
        if (separator != nullptr && !startsMarkedCommand())
        {
            joiner = separator->joiner;
            part.deciding = separator->deciding;
            take();
        }
        else if (!at(Token::EndOfInput) && !peek().isFirstOnLine)
        {
            failExpected("the end of the command");
        }
        if (_lastError)
            break;
        startPart();
    }
    reportUnclosedComment();
    line.isIncomplete = _isIncomplete || _cursor.unclosedComment().has_value();
    noteRest();
    line.tokens = std::move(_taken);
    line.hereLines = _cursor.hereLines();
    return result;
}

/// Keeps the tokens behind an error for ParsedLine::tokens. A string that is not closed reaches to the end.
void Parser::noteRest()
{
    auto const isInString = _unclosedLine && _lastError;
    while (_cursor.current().kind != Token::EndOfInput)
    {
        if (!isInString)
            noteToken();
        _cursor.advance();
    }
    if (!isInString)
        return;
    auto const& end = _cursor.current().range;
    _taken.push_back({ .kind = Token::String,
                       .word = Word::None,
                       .range = { .line = _lastError->line,
                                  .column = _lastError->column,
                                  .endLine = end.line,
                                  .endColumn = end.column },
                       .isBareWord = false,
                       .hasSpaceBefore = true });
}

/// Finds the first token of the next part.
void Parser::startPart()
{
    _cursor.startPart();
    readFirst();
}

/// Reads a part. The current token is its first one.
/// @param joiner When it runs.
LinePart Parser::parsePart(Joiner joiner)
{
    auto const first = peek();
    _partStart = first.range;
    auto const text = startingText(first.range);
    auto const start = classifyStart(text, *_scope);
    auto const& rule = partRuleOf(start.kind);
    _nodeCount = 0;
    _nameChange = NameChange::None;
    _listNames = 0;
    _ownNames.clear();
    // Behind another part, `&&` and `||` go from left to right: `make && test () || undo ()` has three parts.
    _valueDivision = joiner == Joiner::Always ? Division::BeforeParts : Division::Always;
    auto const blockColumn = rule.column == 0 ? std::optional { first.layoutColumn } : std::nullopt;
    _layout = { .column = rule.column == 0 ? first.layoutColumn : rule.column,
                .blockColumn = 1,
                .anchor = first.serial,
                .semicolon = Semicolon::EndsStatement,
                .division = rule.division == Division::BeforeParts ? _valueDivision : rule.division };

    if (at(Token::EndOfInput) || std::ranges::contains(Continuations, first.kind))
        failExpected("a command");
    else if (start.kind == StartKind::Ambiguous)
        fail(first.range, start.message, start.hint);
    else if (rule.parse == nullptr)
        fail(first.range, std::format("'{}' is not supported yet at the prompt", shownCode(wordOf(text))));

    auto item = _failed ? itemOf(errorExpr()) : (this->*rule.parse)();
    if (!_failed && at(Token::Ampersand) && !startsMarkedCommand())
        placeInBackground(item, joiner);
    auto const isStatement = item.stmt != nullptr || isAssignment(*item.expr);
    auto part = LinePart { .joiner = joiner,
                           .role = isStatement ? PartRole::Statement : rule.role,
                           .deciding = Deciding::No,
                           .nameChange = _nameChange,
                           .blockColumn = blockColumn,
                           .range = spanFrom(first.range),
                           .file = {} };
    part.file.statements.push_back(toStatement(std::move(item)));
    part.file.nodeCount = _nodeCount;
    return part;
}

/// @return Whether the current token is the `&` in front of a command, and not the one behind another.
bool Parser::startsMarkedCommand() const noexcept
{
    return at(Token::Ampersand) && peek().isFirstOnLine;
}

/// Lets a part run in the background; the current token is the `&` behind it. Fails if that is not one
/// command of programs.
/// @param item The part.
/// @param joiner When it runs.
void Parser::placeInBackground(Item& item, Joiner joiner)
{
    auto* const command = item.expr == nullptr ? nullptr : std::get_if<CommandExpr>(&item.expr->node);
    auto const isFunction = [](Stage const& stage) {
        return std::holds_alternative<FunctionStage>(stage);
    };
    if (command == nullptr || std::ranges::any_of(command->stages, isFunction))
        failBackgroundValue();
    else if (joiner != Joiner::Always)
        fail(peek().range,
             "'&' cannot start several commands in the background",
             "write a command with '&' on its own, or let a shell run them: sh -c '… && …' &");
    else
        command->placement = JobPlacement::Background;
}

/// Fails because the current token, a `&`, stands behind a function or value.
void Parser::failBackgroundValue()
{
    fail(peek().range,
         "only programs and built-in commands can run in the background, not functions or values",
         "leave the '&' out; '&&' runs the next command if this one succeeds, and (& command)? is what a "
         "command prints, as an argument");
}

/// @return Whether the current token is a `&` behind a function or value of a typed line that is not in
///         brackets or in a function. In a shell it ends the command. As the start of an argument it would
///         run the next command in the foreground, and nobody would see what that prints.
bool Parser::isBehindValueOfPart() const noexcept
{
    return _dialect == Dialect::Prompt && at(Token::Ampersand) && !startsMarkedCommand()
           && _layout.surrounding == Surrounding::Statement && _layout.division != Division::Never;
}

/// Fails if a `&` touches an address without quotes, as in `curl http://x/?a=1&b=2`. It would shorten the
/// address, and run the rest of it as a command.
/// @param word The word in front of the current token.
void Parser::checkAddress(SourceRange const& word)
{
    constexpr auto Scheme = std::string_view { "://" };
    constexpr auto Quotes = std::string_view { "\"'" };
    if (_failed || _dialect == Dialect::File || !at(Token::Ampersand) || peek().hasSpaceBefore
        || isBoundary(peek()) || word.line != peek().range.line || startsRedirect())
        return;
    auto const line = _cursor.restOfLine(word);
    auto const behind = _cursor.restOfLine(peek().range);
    auto const address = line.substr(0, line.size() - behind.size());
    if (!address.contains(Scheme) || Quotes.contains(address.back()))
        return;
    auto const whole = line.substr(0, address.size() + std::min(behind.find_first_of(Blanks), behind.size()));
    // Its quotes or a `$(…)` can reach further than the next blank.
    auto const isPlain = whole.find_first_of("\"'`\\()") == std::string_view::npos;
    auto const quoted = isPlain ? std::format("write \"{}\"", shownCode(whole))
                                : std::string { "put the whole address in quotes" };
    fail(peek().range,
         "the address ends in front of this '&', and what follows would be another command",
         whole.size() == address.size() + 1
             ? std::format("{}, or a blank in front of the '&' to run the command in the background", quoted)
             : quoted);
}

/// Fails if a comment such as `//b` touches a word behind an expression. In a shell it would be an argument,
/// and it must not disappear without a message.
void Parser::checkPathInComment()
{
    if (_dialect == Dialect::File || _failed)
        return;
    constexpr auto Slashes = std::string_view { "//" };
    auto place = _cursor.previousRange();
    place.line = place.endLine;
    place.column = place.endColumn;
    auto const rest = _cursor.restOfLine(place);
    auto const comment = withoutBlanks(rest);
    if (!comment.starts_with(Slashes) || startsLineComment(comment))
        return;
    place.column += static_cast<uint32_t>(rest.size() - comment.size());
    place.endColumn = place.column + static_cast<uint32_t>(Slashes.size());
    fail(place,
         "'//' starts a comment",
         "put a path that starts with it in quotes, or a space behind the '//'");
    _isIncomplete = false;
}

/// Reads a part that is an expression.
Parser::Item Parser::parseBareValue()
{
    auto value = parseExpr();
    checkPathInComment();
    return itemOf(std::move(value));
}

/// Reads a part that is a command, with or without a `&`.
Parser::Item Parser::parseBareCommand()
{
    auto const start = peek().range;
    auto command = readBareCommand();
    return finishCommand(start, std::move(command));
}

/// Makes a part of a command. In front of a `|>` stands what it prints: `cmd |> f` is `(& cmd)? |> f`.
/// @param start Where it starts.
/// @param read The command, which has just been read.
Parser::Item Parser::finishCommand(SourceRange const& start, CommandExpr read)
{
    auto const range = spanFrom(start);
    auto const* const program = std::get_if<ProgramStage>(&read.stages.front());
    auto const* const builtin = program == nullptr ? nullptr : builtinOf(*program);
    if (at(Token::ForwardPipe) && builtin != nullptr && builtin->placement == CommandPlacement::OnlyStage)
        fail(program->program.range,
             std::format("'{}' acts on the shell itself, so it cannot give its output to a function",
                         builtin->name),
             "write it on a line of its own");
    auto command = make<Expr>(range, std::move(read));
    if (_failed || !at(Token::ForwardPipe))
        return itemOf(std::move(command));
    return itemOf(parseBehindValue(start, makeResultValue(range, std::move(command))));
}

/// Reads the command of a part.
CommandExpr Parser::readBareCommand()
{
    if (at(Token::Ampersand))
        return readCommand();
    auto const nesting = Nesting { *this };
    returnToCommand();
    _layout.anchor = peek().serial;
    return readStages({}, {});
}

/// Reads a function `unit -> T` that is called without `()`.
Parser::Item Parser::parseUnitCall()
{
    auto const start = peek().range;
    auto function = parsePostfix();
    auto const range = spanFrom(start);
    auto const behind = SourceRange { .line = range.endLine,
                                      .column = range.endColumn,
                                      .endLine = range.endLine,
                                      .endColumn = range.endColumn };
    auto arguments = std::vector<ExprPtr> {};
    arguments.push_back(make<Expr>(behind, UnitLit {}));
    auto call = make<Expr>(range, Call { .callee = std::move(function), .arguments = std::move(arguments) });
    return itemOf(parseBehindValue(start, std::move(call)));
}

/// Reads a function with `...rest` and the words behind it: `ll -a src` is `ll "-a" "src"`. The parameters in
/// front of `...rest` get one text each. The others get one list, so that a pattern can become several
/// elements.
Parser::Item Parser::parseVariadicCall()
{
    auto const start = peek().range;
    auto const name = std::string { wordOf(startingText(start)) };
    auto const fixedArguments = _scope->meaningOf(name).fixedArguments;
    _layout.anchor = peek().serial;
    // Behind a blank, `.git` and `?.txt` are words.
    auto function = parsePrimary();
    while (at(Token::Dot) && !peek().hasSpaceBefore)
        function = parseField(start, std::move(function));
    auto stage = ProgramStage {
        .range = start,
        .kind = ProgramKind::Name,
        .program = { .kind = ArgumentKind::Word, .range = function->range, .parts = {}, .value = nullptr },
        .arguments = {},
        .redirects = {}
    };
    returnToCommand();
    parseWords(stage);
    auto const isOperator = !isBoundary(peek()) && (at(Token::Pipe) || at(Token::Ampersand));
    if (!_failed && (isOperator || !stage.redirects.empty()))
        failProgramNeeded(start, name);
    auto command = CommandExpr {};
    command.stages.emplace_back(std::move(stage));
    endCommand(command);
    auto words = std::move(std::get<ProgramStage>(command.stages.front()).arguments);
    auto const range = spanFrom(start);
    if (_failed)
        return itemOf(errorExpr());

    auto arguments = std::vector<ExprPtr> {};
    auto const fixed = std::min<std::size_t>(fixedArguments, words.size());
    for (auto& word: std::span { words }.first(fixed))
        arguments.push_back(makeFixedArgument(std::move(word), name));
    if (words.size() < fixedArguments)
    {
        if (!arguments.empty())
            function =
                make<Expr>(range, Call { .callee = std::move(function), .arguments = std::move(arguments) });
        return itemOf(parseBehindValue(start, std::move(function)));
    }
    words.erase(words.begin(), words.begin() + static_cast<std::ptrdiff_t>(fixed));
    if (words.empty())
    {
        arguments.push_back(
            make<Expr>(range, List { .elements = {}, .separator = ListSeparator::Semicolon }));
    }
    else
    {
        auto const place = SourceRange { .line = words.front().range.line,
                                         .column = words.front().range.column,
                                         .endLine = words.back().range.endLine,
                                         .endColumn = words.back().range.endColumn };
        arguments.push_back(make<Expr>(place, WordList { .words = std::move(words) }));
    }
    // Only a name takes the arguments behind the fixed ones one by one. In parentheses it takes the list.
    auto const place = function->range;
    auto callee = make<Expr>(place, Paren { .inner = std::move(function) });
    auto call = make<Expr>(range, Call { .callee = std::move(callee), .arguments = std::move(arguments) });
    return itemOf(parseBehindValue(start, std::move(call)));
}

/// Fails because something stands behind a function that only a program can have in front of it.
/// @param start Where the part starts.
/// @param name The name of the function.
void Parser::failProgramNeeded(SourceRange const& start, std::string const& name)
{
    auto const text = startingText(start);
    auto const command = _scope->commandOf(name);
    auto const behind = std::string { syntax::partOf(text).substr(name.size()) };
    fail(start,
         std::format("'{}' is a function, and '|', '&' and redirects need a program", name),
         command.empty()
             ? "write the program that the function runs, or give its value to a function with '|>'"
             : std::format("write {}", shownCode(command + behind)));
}

/// Makes the argument for a parameter in front of `...rest`. It has to be there exactly once.
/// @param argument The word.
/// @param name The name of the function.
ExprPtr Parser::makeFixedArgument(CommandArgument argument, std::string const& name)
{
    auto const isPlain = [](WordPart const& part) {
        return part.kind != WordPartKind::Glob && part.kind != WordPartKind::Braces;
    };
    auto const range = argument.range;
    makeOneWord(argument, name);
    if (argument.kind != ArgumentKind::Splat && std::ranges::all_of(argument.parts, isPlain))
        return makeText(std::move(argument));
    auto const quoted = quotedExpansion(range);
    fail(range,
         std::format("this can be none or several, but '{}' takes one argument here", name),
         quoted.empty() ? std::string { "put it in \"…\" for one text" }
                        : std::format("write {} for one text", quoted));
    return errorExpr();
}

/// @param word A word of a command.
/// @return It in quotes if it is only a `$NAME` or `$(…)`, which can be none or several words, while with
///         quotes it is exactly one; empty if it is something else.
std::string Parser::quotedExpansion(SourceRange const& word) const
{
    auto const line = _cursor.restOfLine(word);
    if (word.line != word.endLine || !line.starts_with('$'))
        return {};
    auto const behind = _cursor.restOfLine({ .line = word.endLine,
                                             .column = word.endColumn,
                                             .endLine = word.endLine,
                                             .endColumn = word.endColumn });
    return std::format("\"{}\"", shownCode(line.substr(0, line.size() - behind.size())));
}

/// Reads `ls`, `ls folder` or `ps`, which call the built-in function that gives a list. The start of a part
/// is looked at as a text, so what is read here can still turn out to be a command.
Parser::Item Parser::parseStructuredList()
{
    auto const start = peek().range;
    auto const& list = *findRow(ListCommands, std::string_view { peek().text }, &ListCommand::name);
    auto command = readBareCommand();
    auto const range = spanFrom(start);
    if (_failed)
        return itemOf(errorExpr());

    auto* const stage = std::get_if<ProgramStage>(&command.stages.front());
    auto const isPiped = at(Token::ForwardPipe);
    if (isPiped && stage != nullptr && stage->arguments.size() == 1)
        makeOneWord(stage->arguments.front(), list.name);
    auto const isCall = command.stages.size() == 1 && stage != nullptr && stage->redirects.empty()
                        && stage->arguments.size() <= (list.takesFolder ? 1U : 0U)
                        && std::ranges::all_of(stage->arguments, isText);
    if (!isCall && !isPiped)
        return itemOf(make<Expr>(range, std::move(command)));
    if (!isCall)
    {
        auto const isOneWord = command.stages.size() == 1 && stage != nullptr && stage->redirects.empty()
                               && stage->arguments.size() == 1 && list.takesFolder;
        auto const quoted = isOneWord ? quotedExpansion(stage->arguments.front().range) : std::string {};
        fail(range,
             std::format("'{}' in front of '|>' takes one folder", list.name),
             quoted.empty() ? std::format("write (& {})? |> … for the text of the command",
                                          shownCode(stageOf(_cursor.restOfLine(start))))
                            : std::format("write {} {} |> …", list.name, quoted));
        return itemOf(errorExpr());
    }

    auto function = make<Expr>(stage->program.range, BuiltinName { .name = std::string { list.name } });
    auto arguments = std::vector<ExprPtr> {};
    if (!stage->arguments.empty())
        arguments.push_back(makeName(std::move(stage->arguments.front())));
    else if (list.takesFolder)
        arguments.push_back(make<Expr>(range, StringLit { .value = "." }));
    else
        arguments.push_back(make<Expr>(range, UnitLit {}));
    auto call = make<Expr>(range, Call { .callee = std::move(function), .arguments = std::move(arguments) });
    if (!isPiped)
        return itemOf(std::move(call));
    return itemOf(
        parseBehindValue(start, list.canFail ? makeResultValue(range, std::move(call)) : std::move(call)));
}

/// Makes `(expr)?`, where a command gives what it prints.
/// @param range Where the expression stands.
ExprPtr Parser::makeResultValue(SourceRange const& range, ExprPtr expr)
{
    auto paren = make<Expr>(range, Paren { .inner = std::move(expr) });
    return make<Expr>(range, Unary { .op = UnaryOp::Propagate, .operand = std::move(paren) });
}

/// Makes an expression of type `str` of an argument that is one text.
ExprPtr Parser::makeText(CommandArgument argument)
{
    if (argument.kind == ArgumentKind::Value)
        return std::move(argument.value);
    auto parts = std::vector<ExprPtr> {};
    for (auto& part: argument.parts)
    {
        auto value = part.value ? std::move(part.value)
                                : make<Expr>(part.range, StringLit { .value = std::move(part.text) });
        if (part.kind == WordPartKind::Home)
            value = makeBuiltinCall("Command.home", part.range, std::move(value));
        parts.push_back(std::move(value));
    }
    if (parts.size() == 1)
        return std::move(parts.front());
    auto const extraLevels = parts.size();
    return make<Expr>(argument.range, Interpolation { .parts = std::move(parts) }, extraLevels);
}

/// Makes the operand of `ls` of an argument that is one text. The function reads some characters as a
/// pattern, but here they belong to the name: a word with a pattern does not come here.
ExprPtr Parser::makeName(CommandArgument argument)
{
    auto const range = argument.range;
    auto text = makeText(std::move(argument));
    if (isPlainName(*text))
        return text;
    return makeBuiltinCall("Command.quote", range, std::move(text));
}

/// Reads the operators behind a value that the start of a part stands for.
/// @param start Where the part starts.
/// @param value The value.
ExprPtr Parser::parseBehindValue(SourceRange const& start, ExprPtr value)
{
    _layout.division = _valueDivision;
    auto expr = parseOperatorsBehind(start, _placeholders.count, std::move(value), Precedence::Assign);
    checkPathInComment();
    return expr;
}

/// @param place The first token of a part.
/// @return The text from there on, up to the end of the line. Lines below also belong to it if they can tell
///         what the part is: those that begin with a `|` or `|>`, since `ls` in front of a `|` is a command,
///         those up to the end of a `$(…)` at the start, and those behind a `\` at the end of a line.
std::string Parser::startingText(SourceRange const& place) const
{
    auto text = std::string { _cursor.restOfLine(place) };
    auto first = std::size_t { place.line } + 1;
    auto const lineAt = [this](std::size_t line) {
        auto const number = static_cast<uint32_t>(line);
        return _cursor.restOfLine({ .line = number, .column = 1, .endLine = number, .endColumn = 1 });
    };
    // A string or comment can take it further than a `\` does.
    auto const last = place.line + codeLinesFrom(_cursor.sourceBehind(place));
    for (; first < last && first <= _cursor.lineCount(); ++first)
    {
        if (isContinuedBelow(text))
            text.pop_back();
        else
            text += '\n';
        text += lineAt(first);
    }
    // The lines of here-documents are text, whatever they look like.
    for (auto const& delimiter: hereDelimitersIn(text))
    {
        auto const isEnd = [&, body = first](std::size_t line) {
            auto rest = lineAt(line);
            if (delimiter.tabs == TabHandling::Remove)
                rest.remove_prefix(std::min(rest.find_first_not_of('\t'), rest.size()));
            auto const isJoined = delimiter.expansion == HereExpansion::Expanded && line > body
                                  && joinsNextLine(lineAt(line - 1));
            return !isJoined && rest == delimiter.text;
        };
        while (first <= _cursor.lineCount() && !isEnd(first))
            ++first;
        ++first;
    }
    for (auto const line: std::views::iota(std::min(first, _cursor.lineCount() + 1), _cursor.lineCount() + 1))
    {
        auto const number = static_cast<uint32_t>(line);
        auto const next =
            _cursor.restOfLine({ .line = number, .column = 1, .endLine = number, .endColumn = 1 });
        if (goesOnBelow(text))
        {
            text.pop_back();
            text += next;
            continue;
        }
        auto const below = withoutBlanks(next);
        if (below.empty() || startsLineComment(below) || isBlockComment(below))
            continue;
        auto const part = syntax::partOf(text);
        auto const behind = withoutBlanks(std::string_view { text }.substr(part.size()));
        auto const isContinued = (below.starts_with('|') && !below.starts_with("||")
                                  && (behind.empty() || behind.starts_with('#')))
                                 || (text.starts_with("$(") && !substitutionLength(text));
        if (!isContinued)
            break;
        text = std::format("{} {}", part, below);
    }
    return text;
}

/// @return Whether the current token is a `&&` or `||` that ends the part, instead of an operator on truth
///         values. The text behind it decides, unless the part is a command.
bool Parser::dividesLine()
{
    if (_layout.division == Division::Never || (!at(Token::AmpAmp) && !at(Token::PipePipe)))
        return false;
    if (_layout.division == Division::Always)
        return true;
    if (_cursor.hasPathBehind())
        return true;
    auto const& next = _cursor.next();
    if (next.kind == Token::EndOfInput)
        return false;
    auto const kind = classifyStart(startingText(next.range), *_scope).kind;
    return std::ranges::contains(DividingKinds, kind)
           || (_layout.division == Division::BeforeParts && std::ranges::contains(DividingCalls, kind));
}

/// @return Whether the current token ends a command, so that the line goes on with another part.
bool Parser::endsPartOfLine()
{
    if (_dialect == Dialect::File || _layout.surrounding != Surrounding::Statement)
        return false;
    auto const isInBackground = at(Token::Ampersand) && !startsMarkedCommand();
    if (isInBackground && _layout.division != Division::Always)
        fail(peek().range,
             "a command in a definition or construct cannot run in the background",
             "write it as a command of its own, with the '&' at its end");
    return isInBackground || at(Token::Semicolon) || at(Token::DblSemicolon)
           || (_layout.division != Division::Never && (at(Token::AmpAmp) || at(Token::PipePipe)));
}

bool changesNames(std::string_view command) noexcept
{
    return std::ranges::contains(NameChangers, command);
}

/// Remembers that the current part can change the names in scope if it has a command that does.
/// @param program The name of the program.
void Parser::noteNameChange(CommandArgument const& program)
{
    if (program.parts.size() == 1 && program.parts.front().kind == WordPartKind::Text
        && changesNames(program.parts.front().text))
        _nameChange = NameChange::Possible;
}

/// Lets the current token continue what stands above it, wherever it starts. For the prompt, where the text
/// in front of it would not be complete otherwise.
void Parser::continueLine()
{
    if (_dialect == Dialect::Prompt && peek().isFirstOnLine && !startsDefinition(peek()))
        _layout.anchor = peek().serial;
}

/// Fails if the value of a definition, which starts at the current token, is a command without `&`. The names
/// are those of the line, so it must not be in a function.
void Parser::checkCommandAsValue(Opening const& opening, SourceRange const& name)
{
    if (_layout.division == Division::Never || peek().isFirstOnLine || at(Token::Ampersand)
        || at(Token::EndOfInput))
        return;
    auto const text = _cursor.restOfLine(peek().range);
    // The value of a variable or the output of a command is a value here.
    if (text.starts_with('$'))
        return;
    auto const kind = classifyStart(text, *_scope).kind;
    auto const isList = kind == StartKind::StructuredList;
    if (kind != StartKind::Command && !isList)
        return;
    auto const part = syntax::partOf(text);
    auto const command = withoutBlanksBehind(
        part.substr(0, findOutside(part, [](auto rest) { return rest.starts_with("|>"); })));
    auto const argument = withoutBlanks(command.substr(wordOf(command).size()));
    auto const isOption =
        argument.size() > 1 && argument.front() == '-' && !startsWithBlank(argument.substr(1));
    auto const stage = stageOf(command);
    // The `|` of a `?|` is no pipe.
    auto const isPiped = stage.size() < command.size() && !stage.ends_with('?');
    // A name alone can be a mistake in the name of a value, and that is what the checker says.
    auto const isUnknown = longestName(text, *_scope).first.empty() && operatorBeforeBlank(argument).empty();
    // With a capital letter, it is rather a case or a type than a program.
    auto const isCase = isCapitalized(wordOf(command)) && simpleName(command) == wordOf(command);
    if (!isList && (argument.empty() || (!isOption && !isPiped && (!isUnknown || isCase))))
        return;
    auto const definition = _cursor.restOfLine(opening.range);
    auto const head = name.line == peek().range.line
                          ? shownCode(definition.substr(0, definition.size() - text.size()))
                          : std::string_view {};
    auto const behind = shownCode(part.substr(command.size()));
    if (!isList)
    {
        fail(peek().range,
             "a command as a value needs a '&' and parentheses",
             std::format("write {}(& {})?{}", head, shownCode(command), behind));
        return;
    }
    auto const call = listCallText(command);
    auto const canFail = findRow(ListCommands, wordOf(command), &ListCommand::name)->canFail;
    auto hint = std::format("write {}{}{}{}", head, call, canFail ? "?" : "", behind);
    // In a file, this would be the call, which gives a result.
    if (canFail && behind.empty() && (startsWithString(argument) || argument.starts_with('(')))
        hint += std::format(" for the list, or {}{} for the result", head, call);
    fail(peek().range, "a list as a value needs the function with its argument, in parentheses", hint);
}

/// Remembers a name, which can hide a built-in function that gives a list.
/// @param name A name that the current part defines.
void Parser::noteName(std::string_view name)
{
    if (_dialect == Dialect::Prompt)
        _ownNames.emplace_back(name);
    if (findRow(ListCommands, name, &ListCommand::name) != nullptr)
        ++_listNames;
}

/// Fails if what a definition gives can be the function `ls` or `ps` itself. Nobody means that at the prompt,
/// where `ls` alone is a call.
/// @param binding The definition.
void Parser::checkListFunction(Binding const& binding)
{
    if (_dialect == Dialect::File || _failed || _listNames > 0)
        return;
    auto const found = listFunctionAtEnd(*binding.body);
    if (found.row == nullptr || _scope->meaningOf(found.row->name).origin == WordOrigin::User)
        return;
    auto const isResult = found.isResult || !binding.parameters.empty();
    fail(found.expr->range,
         std::format("'{}' alone is the function here, not the list", found.row->name),
         std::format("write {} for the list", isResult ? found.row->call : found.row->list));
    _isIncomplete = false;
}

} // namespace endo::frontend::syntax
