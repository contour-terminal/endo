// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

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
                                                              StartKind::UnitCall,
                                                              StartKind::VariadicCall,
                                                              StartKind::Variables,
                                                              StartKind::Export,
                                                              StartKind::Exit,
                                                              StartKind::Truth,
                                                              StartKind::Ambiguous });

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

    /// @param command `ls`, `ls folder` or `ps`.
    /// @return How to write the call of the function as a value.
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
        return std::format("({} {})?", word, shownCode(folder));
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
        { .kind = StartKind::UnitCall,
          .parse = &Parser::parseUnitCall,
          .division = Division::BeforeCommands },
        { .kind = StartKind::Truth,
          .parse = &Parser::parseBareValue,
          .role = PartRole::Truth,
          .division = Division::Always },
        { .kind = StartKind::VariadicCall, .parse = nullptr },
        { .kind = StartKind::Variables, .parse = nullptr },
        { .kind = StartKind::Export, .parse = nullptr },
        { .kind = StartKind::Exit, .parse = nullptr },
        // Everything else is an expression.
        { .kind = StartKind::Value, .parse = &Parser::parseBareValue, .division = Division::BeforeCommands },
    });
    auto const* const rule = findRow(Rules, kind, &PartRule::kind);
    return rule != nullptr ? *rule : Rules.back();
}

ParsedLine Parser::parseLine(Joiner joiner)
{
    auto line = ParsedLine {};
    readFirst();
    startPart();
    // Behind `&&` and `||`, a part has to follow.
    while (!at(Token::EndOfInput) || joiner != Joiner::Always)
    {
        auto& part = line.parts.emplace_back(parsePart(std::exchange(joiner, Joiner::Always)));
        if (_lastError)
            break;
        if (auto const* const separator = findRow(Separators, peek().kind, &Separator::kind))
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
    return line;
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
    auto const text = startingText(first.range);
    auto const start = classifyStart(text, *_scope);
    auto const& rule = partRuleOf(start.kind);
    _nodeCount = 0;
    _nameChange = NameChange::None;
    // Behind another part, `&&` and `||` go from left to right: `make && test () || undo ()` has three parts.
    _valueDivision = joiner == Joiner::Always ? Division::BeforeCommands : Division::Always;
    auto const isValue = rule.kind != StartKind::Construct && rule.division == Division::BeforeCommands;
    _layout = { .column = rule.column == 0 ? first.layoutColumn : rule.column,
                .blockColumn = 1,
                .anchor = first.serial,
                .semicolon = Semicolon::EndsStatement,
                .division = isValue ? _valueDivision : rule.division };

    if (at(Token::EndOfInput) || std::ranges::contains(Continuations, first.kind))
        failExpected("a command");
    else if (start.kind == StartKind::Ambiguous)
        fail(first.range, start.message, start.hint);
    else if (rule.parse == nullptr)
        fail(first.range, std::format("'{}' is not supported yet at the prompt", shownCode(wordOf(text))));

    auto item = _failed ? itemOf(errorExpr()) : (this->*rule.parse)();
    auto const isStatement = item.stmt != nullptr || isAssignment(*item.expr);
    auto part = LinePart { .joiner = joiner,
                           .role = isStatement ? PartRole::Statement : rule.role,
                           .deciding = Deciding::No,
                           .nameChange = _nameChange,
                           .range = spanFrom(first.range),
                           .file = {} };
    part.file.statements.push_back(toStatement(std::move(item)));
    part.file.nodeCount = _nodeCount;
    return part;
}

/// Fails if a comment such as `//b` touches a word behind an expression. In a shell it would be an argument,
/// and it must not disappear without a message.
void Parser::checkPathInComment()
{
    constexpr auto Slashes = std::string_view { "//" };
    auto place = _cursor.previousRange();
    place.line = place.endLine;
    place.column = place.endColumn;
    auto const rest = _cursor.restOfLine(place);
    auto const comment = withoutBlanks(rest);
    if (_failed || !comment.starts_with(Slashes) || startsLineComment(comment))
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

/// Reads a part that is a command, with or without a `&`. In front of a `|>` stands what it prints:
/// `cmd |> f` is `(& cmd)? |> f`.
Parser::Item Parser::parseBareCommand()
{
    auto const start = peek().range;
    auto read = readBareCommand();
    auto const range = spanFrom(start);
    auto command = make<Expr>(range, std::move(read));
    if (!at(Token::ForwardPipe))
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
    return readStages({}, "the start of the line");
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
    auto const isCall = command.stages.size() == 1 && stage != nullptr && stage->redirects.empty()
                        && stage->arguments.size() <= (list.takesFolder ? 1U : 0U)
                        && std::ranges::all_of(stage->arguments, isText);
    auto const isPiped = at(Token::ForwardPipe);
    if (!isCall && !isPiped)
        return itemOf(make<Expr>(range, std::move(command)));
    if (!isCall)
    {
        fail(range,
             std::format("'{}' in front of '|>' takes one folder", list.name),
             std::format("write (& {})? |> … for the text of the command",
                         shownCode(stageOf(_cursor.restOfLine(start)))));
        return itemOf(errorExpr());
    }

    auto function = make<Expr>(stage->program.range, BuiltinName { .name = std::string { list.name } });
    auto arguments = std::vector<ExprPtr> {};
    if (!stage->arguments.empty())
        arguments.push_back(makeText(std::move(stage->arguments.front())));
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
        {
            auto function = make<Expr>(part.range, BuiltinName { .name = "Command.home" });
            auto user = std::vector<ExprPtr> {};
            user.push_back(std::move(value));
            value =
                make<Expr>(part.range, Call { .callee = std::move(function), .arguments = std::move(user) });
        }
        parts.push_back(std::move(value));
    }
    if (parts.size() == 1)
        return std::move(parts.front());
    auto const extraLevels = parts.size();
    return make<Expr>(argument.range, Interpolation { .parts = std::move(parts) }, extraLevels);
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
/// @return The text from there on, up to the end of the line. Lines below that begin with a `|` or `|>`
/// belong
///         to it, since they can tell what the part is: `ls` in front of a `|` is a command.
std::string Parser::startingText(SourceRange const& place) const
{
    auto text = std::string { _cursor.restOfLine(place) };
    for (auto const line: std::views::iota(std::size_t { place.line } + 1, _cursor.lineCount() + 1))
    {
        auto const number = static_cast<uint32_t>(line);
        auto const below = withoutBlanks(
            _cursor.restOfLine({ .line = number, .column = 1, .endLine = number, .endColumn = 1 }));
        if (below.empty() || startsLineComment(below) || isBlockComment(below))
            continue;
        auto const part = syntax::partOf(text);
        auto const behind = withoutBlanks(std::string_view { text }.substr(part.size()));
        auto const isContinued =
            below.starts_with('|') && !below.starts_with("||") && (behind.empty() || behind.starts_with('#'));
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
    return next.kind != Token::EndOfInput
           && std::ranges::contains(DividingKinds, classifyStart(startingText(next.range), *_scope).kind);
}

/// @return Whether the current token ends a command, so that the line goes on with another part.
bool Parser::endsPartOfLine()
{
    if (_dialect == Dialect::File || _layout.surrounding != Surrounding::Statement)
        return false;
    // On a line of its own, it starts the next command.
    if (at(Token::Ampersand) && !peek().isFirstOnLine)
        fail(peek().range, "running a command in the background is not supported yet");
    return at(Token::Semicolon) || at(Token::DblSemicolon)
           || (_layout.division != Division::Never && (at(Token::AmpAmp) || at(Token::PipePipe)));
}

/// Remembers that the current part can change the names in scope if it has a command that does.
/// @param program The name of the program.
void Parser::noteNameChange(CommandArgument const& program)
{
    if (program.parts.size() == 1 && program.parts.front().kind == WordPartKind::Text
        && std::ranges::contains(NameChangers, program.parts.front().text))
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
    // A name alone can be a mistake in the name of a value, and that is what the checker says.
    auto const isUnknown = longestName(text, *_scope).first.empty() && operatorBeforeBlank(argument).empty();
    if (!isList && (argument.empty() || (!isOption && !isUnknown)))
        return;
    auto const definition = _cursor.restOfLine(opening.range);
    auto const head = name.line == peek().range.line
                          ? shownCode(definition.substr(0, definition.size() - text.size()))
                          : std::string_view {};
    fail(peek().range,
         isList ? "a list as a value needs the function with its argument, in parentheses"
                : "a command as a value needs a '&' and parentheses",
         std::format("write {}{}{}",
                     head,
                     isList ? listCallText(command) : std::format("(& {})?", shownCode(command)),
                     shownCode(part.substr(command.size()))));
}

} // namespace endo::frontend::syntax
