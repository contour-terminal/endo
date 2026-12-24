// SPDX-License-Identifier: Apache-2.0
// `$NAME`, `$?` and `$(command)` at the prompt: in the words and strings of commands, and as values.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/Utf8.hpp>
#include <frontend/catalogue/BuiltinCommands.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/PromptText.hpp>
#include <frontend/syntax/PromptWords.hpp>
#include <frontend/syntax/ShellText.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

namespace
{
    constexpr auto SubstitutionStart = std::string_view { "$(" };

    /// A variable that other shells have although it is not in the environment. Here it would be empty.
    struct ShellVariable
    {
        std::string_view name;    ///< Its name.
        std::string_view instead; ///< What to write for its value; empty if there is nothing.
    };

    constexpr auto ShellVariables = std::to_array<ShellVariable>({
        { .name = "_", .instead = "the argument itself" },
        { .name = "COLUMNS", .instead = "$(tput cols)" },
        { .name = "EPOCHSECONDS", .instead = "$(date +%s)" },
        { .name = "EUID", .instead = "$(id -u)" },
        { .name = "HOST", .instead = "$(hostname)" },
        { .name = "HOSTNAME", .instead = "$(hostname)" },
        { .name = "HOSTTYPE", .instead = "$(uname -m)" },
        { .name = "LINENO", .instead = "" },
        { .name = "LINES", .instead = "$(tput lines)" },
        { .name = "MACHTYPE", .instead = "$(uname -m)" },
        { .name = "OSTYPE", .instead = "$(uname -s)" },
        { .name = "PIPESTATUS", .instead = "$?" },
        { .name = "PPID", .instead = "" },
        { .name = "RANDOM", .instead = "(rand 0 32767)" },
        { .name = "SECONDS", .instead = "$(date +%s)" },
        { .name = "TTY", .instead = "$(tty)" },
        { .name = "UID", .instead = "$(id -u)" },
        { .name = "argv", .instead = "args" },
        { .name = "path", .instead = "$PATH" },
        { .name = "pipestatus", .instead = "$?" },
        { .name = "status", .instead = "$?" },
    });

    /// How to write what a name of the user stands for. In the texts, `{}` stands for the name.
    struct NamedValue
    {
        WordKind kind;             ///< What the name is.
        std::string_view what;     ///< The same in words.
        std::string_view argument; ///< It as an argument.
        std::string_view inText;   ///< It in a hole of a string.
    };

    constexpr auto NamedValues = std::to_array<NamedValue>({
        { .kind = WordKind::Value, .what = "value", .argument = "({})", .inText = "{}" },
        { .kind = WordKind::List, .what = "list", .argument = "...{}", .inText = "{}" },
        { .kind = WordKind::Function, .what = "function", .argument = "({} …)", .inText = "{} …" },
        { .kind = WordKind::UnitFunction, .what = "function", .argument = "({} ())", .inText = "{} ()" },
        { .kind = WordKind::VariadicFunction, .what = "function", .argument = "({} …)", .inText = "{} …" },
    });

    /// The kinds of names that are called.
    constexpr auto Functions =
        std::to_array({ WordKind::Function, WordKind::UnitFunction, WordKind::VariadicFunction });

    /// What to write in place of a command that acts on the shell itself, in a `$(…)`.
    struct SubstitutedCommand
    {
        std::string_view name; ///< The command.
        std::string_view hint; ///< What to write.
    };

    /// The last row is for all others.
    constexpr auto SubstitutedCommands = std::to_array<SubstitutedCommand>({
        { .name = "cd",
          .hint = "write $(realpath DIR) for the full path of a folder, or $(sh -c 'cd DIR && …') for a "
                  "script of another shell" },
        { .name = "",
          .hint = "write it on a line of its own, or $(sh -c '…') for a script of another shell" },
    });

    /// The tokens that would start another command.
    constexpr auto CommandSeparators = std::to_array<Token>(
        { Token::Semicolon, Token::DblSemicolon, Token::AmpAmp, Token::PipePipe, Token::Ampersand });

    /// @param text A text.
    /// @param start Where it starts.
    /// @param end A range.
    /// @return The number of its bytes up to the end of the range; nothing if the text ends before.
    [[nodiscard]] std::optional<std::size_t> lengthUntil(std::string_view text,
                                                         SourceRange start,
                                                         SourceRange const& end)
    {
        auto length = std::size_t { 0 };
        while (std::pair { start.line, start.column } < std::pair { end.endLine, end.endColumn })
        {
            if (length == text.size())
                return std::nullopt;
            auto const character = text.substr(length, firstCharacterOf(text.substr(length)).length);
            start = placeBehind(character, start);
            length += character.size();
        }
        return length;
    }
} // namespace

bool isVariableOfOtherShells(std::string_view name) noexcept
{
    return std::ranges::contains(ShellVariables, name, &ShellVariable::name);
}

/// @return Whether the current token stands for a text that is known only when the line runs.
bool Parser::startsExpansion() const noexcept
{
    return _dialect == Dialect::Prompt && std::ranges::contains(ExpansionStarts, peek().kind);
}

/// Reads `$NAME`, `$?` or `$(command)` as a part of a word of a command.
WordPart Parser::parseExpansion()
{
    auto value = ExprPtr {};
    if (at(Token::DollarRndOpen))
    {
        value = parseSubstitution();
        returnToCommand();
    }
    else if (at(Token::DollarQuestion))
    {
        auto parts = std::vector<ExprPtr> {};
        parts.push_back(parseExitCode());
        auto const range = parts.front()->range;
        value = make<Expr>(range, Interpolation { .parts = std::move(parts) });
    }
    else
    {
        value = parseVariable();
    }
    auto const range = value->range;
    return { .kind = WordPartKind::Expansion, .range = range, .text = {}, .value = std::move(value) };
}

/// Makes a list of an argument that is only a `$NAME` or `$(command)`: an empty variable is no argument, and
/// each word of an output is one.
/// @param argument The argument, with one part.
/// @param kind The token that it started with.
/// @param name For a variable its name.
void Parser::divideExpansion(CommandArgument& argument, Token kind, std::string const& name)
{
    auto const isVariable = kind == Token::DollarName || kind == Token::DollarBraceName;
    if (_failed || (!isVariable && kind != Token::DollarRndOpen))
        return;
    auto text = std::move(argument.parts.front().value);
    auto const range = text->range;
    argument.parts.clear();
    argument.kind = ArgumentKind::Splat;
    if (!isVariable)
    {
        argument.value = makeBuiltinCall("Prompt.words", range, std::move(text));
        return;
    }
    // `if $NAME == "" then [] else [$NAME]`, since a name for the value could hide one of the user.
    auto nothing = make<Expr>(range, StringLit { .value = {} });
    auto condition = make<Expr>(
        range, Binary { .op = BinaryOp::Equal, .left = std::move(text), .right = std::move(nothing) });
    auto none = make<Expr>(range, List { .elements = {}, .separator = ListSeparator::Semicolon });
    auto elements = std::vector<ExprPtr> {};
    elements.push_back(makeVariable(name, range));
    auto one =
        make<Expr>(range, List { .elements = std::move(elements), .separator = ListSeparator::Semicolon });
    auto branches = std::vector<Branch> {};
    branches.push_back({ .range = range, .condition = std::move(condition), .body = std::move(none) });
    argument.value = make<Expr>(range, If { .branches = std::move(branches), .otherwise = std::move(one) });
}

/// Makes sure that a word such as `$DIR/x` or `$(cmd)/x` never means a path from the root: if what stands in
/// front of the `/` is empty when the line runs, the command does not start.
/// @param argument A word.
void Parser::guardPath(CommandArgument& argument)
{
    if (_failed || _dialect == Dialect::File)
        return;
    // What stands in front of the first text, and the string around the last of it, if there is one.
    auto leads = std::vector<ExprPtr*> {};
    auto* string = static_cast<Expr*>(nullptr);
    auto next = std::string_view {};
    // Goes on up to a text, or to something that is never empty.
    auto const isLead = [&](ExprPtr& value, Expr* around) {
        if (auto const* const text = std::get_if<StringLit>(&value->node))
        {
            next = text->value;
            return next.empty();
        }
        if (std::holds_alternative<BuiltinName>(value->node))
            return false;
        leads.push_back(&value);
        string = around;
        return true;
    };
    auto const isLeadPart = [&](WordPart& part) {
        if (!part.value)
        {
            next = part.text;
            return false;
        }
        auto* const text = std::get_if<Interpolation>(&part.value->node);
        if (text == nullptr)
            return isLead(part.value, nullptr);
        // The holes of a `$"…"` hold what the user means.
        return !_cursor.restOfLine(part.range).starts_with("$\"")
               && std::ranges::all_of(text->parts,
                                      [&](ExprPtr& piece) { return isLead(piece, part.value.get()); });
    };
    static_cast<void>(std::ranges::all_of(argument.parts, isLeadPart));
    auto const isPath = next.starts_with('/') || next.starts_with("{/") || next.contains(",/");
    if (leads.empty() || !isPath)
        return;

    auto const range = SourceRange { .line = (*leads.front())->range.line,
                                     .column = (*leads.front())->range.column,
                                     .endLine = (*leads.back())->range.endLine,
                                     .endColumn = (*leads.back())->range.endColumn };
    auto message = rootPathMessage(range);
    auto value = std::move(*leads.back());
    if (leads.size() > 1)
    {
        auto pieces = std::vector<ExprPtr> {};
        for (auto* const lead: leads | std::views::take(leads.size() - 1))
        {
            auto const place = (*lead)->range;
            pieces.push_back(std::exchange(*lead, make<Expr>(place, StringLit { .value = {} })));
        }
        pieces.push_back(std::move(value));
        auto const extraLevels = pieces.size();
        value = make<Expr>(range, Interpolation { .parts = std::move(pieces) }, extraLevels);
    }
    auto& place = *leads.back();
    place = makeNotEmpty(range, std::move(message), std::move(value));
    if (string == nullptr)
        return;
    auto const levels = static_cast<uint32_t>(std::get<Interpolation>(string->node).parts.size());
    string->height = std::max(string->height, place->height + 1 + levels);
    if (string->height > MaxDepth)
        failTooDeep(string->range);
}

/// Makes `(Command.notEmpty "message" value)?`: if the value is empty, nothing starts.
/// @param range Where the value stands.
/// @param message What to say then.
/// @param value A text.
ExprPtr Parser::makeNotEmpty(SourceRange const& range, std::string message, ExprPtr value)
{
    auto callee = make<Expr>(range, BuiltinName { .name = "Command.notEmpty" });
    auto arguments = std::vector<ExprPtr> {};
    arguments.push_back(make<Expr>(range, StringLit { .value = std::move(message) }));
    arguments.push_back(std::move(value));
    auto call = make<Expr>(range, Call { .callee = std::move(callee), .arguments = std::move(arguments) });
    return makeResultValue(range, std::move(call));
}

/// Makes one word of an argument that is only a `$NAME`, for a command that needs exactly one there. If the
/// variable is empty, the command does not start. Otherwise it is the same as with quotes. Other arguments
/// stay as they are.
/// @param argument The argument.
/// @param command The name of the command, for the message.
void Parser::makeOneWord(CommandArgument& argument, std::string_view command)
{
    auto const line = _cursor.restOfLine(argument.range);
    auto const name = line.starts_with('$') ? variableName(line.substr(line.starts_with("${") ? 2 : 1))
                                            : std::string_view {};
    if (_failed || argument.kind != ArgumentKind::Splat || name.empty())
        return;
    auto message = std::format(
        "'{}' needs one word here, but ${} is empty or not set", shownCode(command), shownCode(name));
    // The same as `"$NAME"`.
    auto pieces = std::vector<ExprPtr> {};
    pieces.push_back(makeNotEmpty(argument.range, std::move(message), makeVariable(name, argument.range)));
    auto value = make<Expr>(argument.range, Interpolation { .parts = std::move(pieces) });
    argument.kind = ArgumentKind::Word;
    argument.value = nullptr;
    argument.parts.push_back({ .kind = WordPartKind::Interpolated,
                               .range = argument.range,
                               .text = {},
                               .value = std::move(value) });
}

/// @param lead Where the variables or outputs stand that a word starts with. The word ends in front of the
///             current token.
/// @return What to say if they are empty.
std::string Parser::rootPathMessage(SourceRange const& lead) const
{
    auto const end = _cursor.previousRange();
    auto const textFrom = [&](uint32_t line, uint32_t column) {
        return _cursor.restOfLine({ .line = line, .column = column, .endLine = line, .endColumn = column });
    };
    auto const withoutQuotes = [](std::string_view text) {
        return text | std::views::filter([](char character) { return character != '"'; })
               | std::ranges::to<std::string>();
    };
    // Up to the end of the word, or of the line if the word has several.
    auto const wordFrom = [&](uint32_t line, uint32_t column) {
        auto const text = textFrom(line, column);
        auto const behind = line == end.endLine ? textFrom(line, end.endColumn).size() : 0;
        return withoutQuotes(text.substr(0, text.size() - behind));
    };
    auto const isOneLine = lead.line == end.endLine;
    auto const written = wordFrom(lead.line, lead.column);
    auto const rest = wordFrom(lead.endLine, lead.endColumn);
    auto const start = std::string_view { written }.substr(
        0, isOneLine ? written.size() - std::min(rest.size(), written.size()) : written.size());
    auto const name = variableName(start.substr(start.starts_with("${") ? 2 : 1));
    auto const isVariable = !name.empty() && start.size() <= name.size() + std::string_view { "${}" }.size();
    return std::format(
        "{} is {}empty, so '{}' would mean '{}'{}",
        shownCode(start),
        start.starts_with(SubstitutionStart) ? "" : "not set or ",
        shownCode(written),
        shownCode(rest),
        isVariable ? std::format("; write $\"{{env \"{}\" ?| \"\"}}/…\" if you mean that", shownCode(name))
                   : "");
}

/// Reads `$NAME` or `${NAME}`.
ExprPtr Parser::parseVariable()
{
    auto const range = peek().range;
    auto const name = peek().text;
    take();
    checkVariable(name, range);
    return makeVariable(name, range);
}

/// Reads `$?`. It is a number.
ExprPtr Parser::parseExitCode()
{
    auto const range = peek().range;
    take();
    return make<Expr>(range, BuiltinName { .name = "Prompt.lastExitCode" });
}

/// Reads `$(command)`, which is `(& command)?`. Behind it, the source is read as an expression.
ExprPtr Parser::parseSubstitution()
{
    auto const nesting = Nesting { *this };
    auto const opening = Opening { .text = SubstitutionStart, .range = peek().range };
    auto layout = bracketLayout(Semicolon::EndsStatement);
    layout.closer = ')';
    auto const scope = LayoutScope { *this, layout };
    _cursor.setMode(ReadMode::Command);
    take();
    if (at(Token::EndOfInput))
        failExpected("a command", "behind", opening);
    auto const start = peek().range;
    auto command = CommandExpr {};
    if (at(Token::Ampersand))
    {
        _cursor.setMode(ReadMode::Expression);
        command = readCommand();
    }
    else
    {
        checkSubstitutedFunction();
        command = readStages({}, SubstitutionStart);
    }
    auto expr = make<Expr>(spanFrom(start), std::move(command));
    expect(Token::RndClose, "to close", opening);
    return makeResultValue(spanFrom(opening.range), std::move(expr));
}

/// Fails if the current token divides the command of a `$(…)` in two.
void Parser::checkSubstitutionEnd()
{
    if (_dialect == Dialect::File || _layout.closer != ')'
        || !std::ranges::contains(CommandSeparators, peek().kind))
        return;
    if (!failShellCommand(_cursor.next()))
        fail(peek().range,
             std::format("{} in '$(…)' is not possible, since that is one command or pipeline",
                         describe(peek())),
             "run the first command on its own, or write $(sh -c '…') for a script of another shell");
}

/// Fails if a command in a `$(…)` acts on the shell itself. In other shells, a copy of the shell runs it, so
/// `$(cd "$DIR" && pwd)` changes nothing there.
/// @param program The name of the command.
/// @return Whether it did.
bool Parser::failShellCommand(SyntaxToken const& program)
{
    auto const* const builtin =
        program.kind == Token::Identifier ? findBuiltinCommand(program.text) : nullptr;
    if (builtin == nullptr || builtin->placement != CommandPlacement::OnlyStage)
        return false;
    auto const* const row = findRow(SubstitutedCommands, builtin->name, &SubstitutedCommand::name);
    fail(program.range,
         std::format("'{}' in '$(…)' would act on the shell itself, not on a copy of it as in other shells",
                     builtin->name),
         std::string { (row != nullptr ? *row : SubstitutedCommands.back()).hint });
    return true;
}

/// Fails if the current token, the first one of a `$(…)`, is the name of a function of the user. A program of
/// this name would run instead.
void Parser::checkSubstitutedFunction()
{
    if (!at(Token::Identifier))
        return;
    auto const name = std::string_view { peek().text };
    if (auto const why = _scope->whyUndefined(name); !why.empty())
        fail(peek().range,
             undefinedMessage(shownCode(name), why),
             std::format("write it again, or $(& {}) for a program of that name", shownCode(name)));
    auto const meaning = _scope->meaningOf(name);
    if (meaning.origin != WordOrigin::User || !std::ranges::contains(Functions, meaning.kind))
        return;
    auto const& row = *findRow(NamedValues, meaning.kind, &NamedValue::kind);
    fail(peek().range,
         std::format("'{}' is a function, but '$(…)' runs a program", shownCode(name)),
         std::format("write {} for the function, or $(& {}) for the program",
                     filled(row.argument, shownCode(name)),
                     shownCode(name)));
}

/// Fails if a `$name` is probably not meant as a variable of the environment, or if it is another variable
/// in other shells.
/// @param name The name.
/// @param range Where the `$name` stands.
void Parser::checkVariable(std::string_view name, SourceRange const& range)
{
    if (std::ranges::contains(_assignedNames, name))
    {
        fail(range,
             std::format("'${}' has another value here than in front of the command", name),
             std::format(
                 "write a command of its own that sets '{}', or its value instead of '${}'", name, name));
        return;
    }
    auto const environment = std::format(R"((env "{}" ?| ""))", shownCode(name));
    auto const meaning = _scope->meaningOf(name);
    auto const isOwn = std::ranges::contains(_ownNames, name);
    auto const isUser = meaning.origin == WordOrigin::User;
    // What a name of the current part is has not been found out yet.
    auto const* const named = findRow(NamedValues, isOwn ? WordKind::Value : meaning.kind, &NamedValue::kind);
    if (named != nullptr && (isOwn || (isUser && meaning.exported == WordExport::No)))
    {
        auto const shown = shownCode(name);
        fail(range,
             std::format("'{}' is a {} here, and no variable of the environment", shown, named->what),
             std::format("write {} for it, $\"…{{{}}}…\" for it in a longer text, or {} for the environment",
                         filled(named->argument, shown),
                         filled(named->inText, shown),
                         environment));
        return;
    }
    if (auto const* const other = findRow(ShellVariables, name, &ShellVariable::name);
        other != nullptr && !isUser)
    {
        auto const instead = other->instead.empty() ? "" : std::format("{}, or ", other->instead);
        fail(range,
             std::format("only other shells set '${}'", name),
             std::format(
                 "write {}{} to read it all the same, if the environment has it", instead, environment));
        return;
    }

    // Shells do not agree on whether such a letter belongs to the name.
    auto const end = SourceRange { .line = range.endLine,
                                   .column = range.endColumn,
                                   .endLine = range.endLine,
                                   .endColumn = range.endColumn };
    constexpr auto LastOfAscii = char32_t { 0x7F };
    auto const behind = _cursor.characterAt(end);
    auto const isLetterBehind = behind > LastOfAscii && !_cursor.isSpaceAt(end) && isNameCharacter(behind);
    if (isLetterBehind && !_cursor.restOfLine(range).starts_with("${"))
        fail(range,
             "the name of a variable ends in front of a letter that is not in ASCII",
             std::format("write ${{{}}} for the variable, and the letter behind it", shownCode(name)));
}

/// Makes `(env "NAME" ?| "")`.
/// @param name The name of the variable.
/// @param range Where it stands.
ExprPtr Parser::makeVariable(std::string_view name, SourceRange const& range)
{
    auto value =
        makeBuiltinCall("env", range, make<Expr>(range, StringLit { .value = std::string { name } }));
    auto fallback = make<Expr>(range, StringLit { .value = {} });
    auto inner = make<Expr>(
        range, Binary { .op = BinaryOp::Default, .left = std::move(value), .right = std::move(fallback) });
    return make<Expr>(range, Paren { .inner = std::move(inner) });
}

/// Makes a call of a built-in function with one argument.
/// @param function Its name.
/// @param range Where the call stands.
/// @param argument The argument.
ExprPtr Parser::makeBuiltinCall(std::string_view function, SourceRange const& range, ExprPtr argument)
{
    auto callee = make<Expr>(range, BuiltinName { .name = std::string { function } });
    auto arguments = std::vector<ExprPtr> {};
    arguments.push_back(std::move(argument));
    return make<Expr>(range, Call { .callee = std::move(callee), .arguments = std::move(arguments) });
}

/// Reads `$NAME` or `${NAME}` in a text; see ExpansionRule::read.
std::size_t Parser::readVariableIn(std::string_view rest,
                                   ExpansionPlace /*place*/,
                                   SourceRange range,
                                   std::vector<ExprPtr>& parts)
{
    auto const isBraced = rest.starts_with("${");
    auto const start = std::size_t { isBraced ? 2U : 1U };
    auto const name = variableName(rest.substr(start));
    if (name.empty() || (isBraced && !rest.substr(start + name.size()).starts_with('}')))
        return 0;
    auto const length = start + name.size() + (isBraced ? 1 : 0);
    range.endColumn = range.column + static_cast<uint32_t>(length);
    checkVariable(name, range);
    parts.push_back(makeVariable(name, range));
    return length;
}

/// Reads `$?` or `${?}` in a text; see ExpansionRule::read.
std::size_t Parser::readExitCodeIn(std::string_view rest,
                                   ExpansionPlace /*place*/,
                                   SourceRange range,
                                   std::vector<ExprPtr>& parts)
{
    auto const length = rest.find('?') + (rest.starts_with("${") ? 2 : 1);
    range.endColumn = range.column + static_cast<uint32_t>(length);
    parts.push_back(make<Expr>(range, BuiltinName { .name = "Prompt.lastExitCode" }));
    return length;
}

/// Reads `$(command)` in a text; see ExpansionRule::read. The text has to be what stands in the source.
std::size_t Parser::readSubstitutionIn(std::string_view rest,
                                       ExpansionPlace /*place*/,
                                       SourceRange range,
                                       std::vector<ExprPtr>& parts)
{
    // A calculation.
    if (rest.starts_with("$(("))
        return 0;
    auto const behindText = _cursor.mark();
    _cursor.jumpInto(range);
    readFirst();
    parts.push_back(parseSubstitution());
    auto const length = lengthUntil(rest, range, _cursor.previousRange());
    // A comment in it can hide the end of the text around it.
    if (!length)
        fail(range, "the ')' of this '$(' stands in a comment", "remove the '#' and what follows it");
    _cursor.returnTo(behindText);
    readFirst();
    return length.value_or(rest.size());
}

} // namespace endo::frontend::syntax
