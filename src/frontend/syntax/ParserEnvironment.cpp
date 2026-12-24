// SPDX-License-Identifier: Apache-2.0
// `NAME=value` at the prompt, and `exit`.
#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/catalogue/BuiltinCommands.hpp>
#include <frontend/syntax/CommandWord.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/PromptText.hpp>
#include <frontend/syntax/PromptWords.hpp>
#include <frontend/syntax/ShellText.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// The tokens that end a part on its line.
    constexpr auto PartEnds = std::to_array<Token>({ Token::EndOfInput,
                                                     Token::Semicolon,
                                                     Token::DblSemicolon,
                                                     Token::AmpAmp,
                                                     Token::PipePipe,
                                                     Token::Ampersand });

    /// Something behind `export` that is no `NAME=value`, but means something in other shells.
    struct ExportOption
    {
        std::string_view text; ///< The option.
        std::string_view hint; ///< What to write.
    };

    constexpr auto ExportOptions = std::to_array<ExportOption>({
        { .text = "-p", .hint = "write env to see all variables" },
        { .text = "-n", .hint = "write unset NAME" },
    });

    /// @param token A token of a command.
    /// @return The name if it starts with `NAME=`; empty otherwise.
    [[nodiscard]] std::string_view assignedName(SyntaxToken const& token) noexcept
    {
        if (token.kind != Token::Identifier)
            return {};
        auto const text = std::string_view { token.text };
        auto const name = text.substr(0, std::min(text.find('='), text.size()));
        return name.size() < text.size() && isVariableName(name) ? name : std::string_view {};
    }

    /// @param word A word behind `export` that is no `NAME=value`.
    /// @param next The source behind it.
    /// @return What to write instead.
    [[nodiscard]] std::string exportHint(std::string_view word, std::string_view next)
    {
        constexpr auto Append = std::string_view { "+=" };
        if (word.empty())
            return "write export NAME=value to set one, or env to see all";
        if (auto const* const option = findRow(ExportOptions, word, &ExportOption::text))
            return std::string { option->hint };
        auto const name = variableName(word);
        if (!name.empty() && name.size() == word.size())
            return withoutBlanks(next).starts_with('=')
                       ? std::format("write export {}=value, without blanks around the '='", name)
                       : std::format("write export {}=value; a value with blanks in it needs quotes", name);
        if (!name.empty() && word.substr(name.size()).starts_with(Append))
            return std::format("write export {}=\"${{{}}}{}\"",
                               name,
                               name,
                               shownCode(word.substr(name.size() + Append.size())));
        return "write export NAME=value; a value with blanks in it needs quotes";
    }

} // namespace

/// @return The built-in command that a stage runs, or null if it runs an external program.
BuiltinCommand const* Parser::builtinOf(ProgramStage const& stage) noexcept
{
    auto const& parts = stage.program.parts;
    auto const isBare =
        stage.kind == ProgramKind::Name && parts.size() == 1 && parts.front().kind == WordPartKind::Text;
    return isBare ? findBuiltinCommand(parts.front().text) : nullptr;
}

/// @return Whether the current token stands behind the last word of a part of the line.
bool Parser::isAtPartEnd() const noexcept
{
    return isBoundary(peek()) || std::ranges::contains(PartEnds, peek().kind);
}

/// Adds a piece of the value of a `NAME=value` that has no quotes. There, no name of a file is matched, and
/// `~` is a home directory at the start of the value and behind each `:`.
/// @param parts The parts of the value so far.
/// @param piece The piece, as a token.
void Parser::addToValue(std::vector<WordPart>& parts, SyntaxToken piece)
{
    constexpr auto NextFolder = std::string_view { ":~" };
    constexpr auto Meanings = std::string_view { " \t\n;|&<>()'\"`$" };
    auto position = parts.empty() ? WordPosition::Start : WordPosition::BehindString;
    auto rest = std::exchange(piece.text, {});
    while (!rest.empty() && !_failed)
    {
        // The `:` belongs to what stands in front of it.
        auto const split = rest.find(NextFolder);
        auto const length = split == std::string::npos ? rest.size() : split + 1;
        auto const end = placeBehind(std::string_view { rest }.substr(0, length), piece.range);
        piece.text = rest.substr(0, length);
        piece.range.endLine = end.line;
        piece.range.endColumn = end.column;
        checkWord(piece, position, piece.range, CommandPart::Argument);
        // Behind `NAME=`, a `\` escaped these, but in a path from a drive it separates folders.
        if (!hasEscapes(piece.text, position, _dialect)
            && piece.text.find_first_of(Meanings) != std::string::npos)
            fail(piece.range,
                 "a path from a drive cannot have such a character without quotes",
                 std::format("write '{}' with single quotes around the whole path", "C:\\My Files"));
        for (auto& part: partsOf(piece, position))
        {
            if (part.kind == WordPartKind::Braces)
                fail(part.range,
                     std::format("'{}' in the value of a variable is not one text", part.text),
                     "put it in quotes");
            if (part.kind == WordPartKind::Glob)
                part.kind = WordPartKind::Text;
            part.matching = FileMatching::None;
            if (part.kind != WordPartKind::Text || parts.empty() || parts.back().kind != WordPartKind::Text)
            {
                parts.push_back(std::move(part));
                continue;
            }
            parts.back().text += part.text;
            parts.back().range.endLine = part.range.endLine;
            parts.back().range.endColumn = part.range.endColumn;
        }
        rest.erase(0, length);
        piece.range.line = end.line;
        piece.range.column = end.column;
        position = WordPosition::Start;
    }
}

/// Reads `NAME=value` in a command of the prompt; the current token starts with it. The value is one text.
EnvBinding Parser::parseAssignment()
{
    auto word = peek();
    auto const start = word.range;
    auto name = std::string { assignedName(word) };
    auto parts = std::vector<WordPart> {};
    take();
    word.text.erase(0, name.size() + 1);
    word.range.column += static_cast<uint32_t>(name.size() + 1);
    auto const valueRange = word.range;
    addToValue(parts, std::move(word));
    while (!_failed && !peek().hasSpaceBefore && startsWord(peek()) && !at(Token::RndOpen))
    {
        if (at(Token::Identifier))
        {
            word = peek();
            take();
            addToValue(parts, std::move(word));
        }
        else
        {
            parseWordPart(parts, CommandPart::Argument);
        }
    }
    if (at(Token::RndOpen) && !peek().hasSpaceBefore)
        fail(peek().range,
             "a value in parentheses cannot touch a word",
             std::format("write let export {} = … for an expression", name));
    // `~` that touches quotes is no home directory.
    for (auto& part: parts)
        if (part.kind == WordPartKind::Home && &part != &parts.back() && std::next(&part)->value)
        {
            part.kind = WordPartKind::Text;
            part.text.insert(0, 1, '~');
        }
    auto const range = spanFrom(start);
    checkAddress(valueRange);
    auto value = parts.empty() ? make<Expr>(range, StringLit { .value = {} })
                               : makeText({ .kind = ArgumentKind::Word,
                                            .range = range,
                                            .parts = std::move(parts),
                                            .value = nullptr });
    return { .range = range, .name = std::move(name), .value = std::move(value) };
}

/// Reads as many `NAME=value` as there are, from the current token on.
std::vector<EnvBinding> Parser::parseAssignments()
{
    auto bindings = std::vector<EnvBinding> {};
    while (!_failed && !isBoundary(peek()) && !assignedName(peek()).empty())
    {
        if (std::ranges::contains(bindings, assignedName(peek()), &EnvBinding::name))
            fail(peek().range, std::format("'{}' is set twice", assignedName(peek())), "remove one of them");
        bindings.push_back(parseAssignment());
        _assignedNames.push_back(bindings.back().name);
    }
    _assignedNames.clear();
    return bindings;
}

/// Reads `export NAME=value …`, which is a call of `Env.set` for each variable. All values are computed
/// before the first variable is set: `let (value0, value1) = (…, …)` stands in front of the calls.
Parser::Item Parser::parseExport()
{
    auto const start = peek().range;
    returnToCommand();
    _layout.anchor = peek().serial;
    take();
    auto bindings = parseAssignments();
    if (!_failed && (bindings.empty() || !isAtPartEnd()))
    {
        auto const isMissing = isAtPartEnd();
        auto const source = isMissing ? std::string_view {} : _cursor.restOfLine(peek().range);
        auto const word = source.substr(0, std::min(source.find_first_of(Blanks), source.size()));
        fail(isMissing ? spanFrom(start) : peek().range,
             isMissing ? std::string { "'export' needs a variable and its value" }
                       : std::format("'{}' behind 'export' is no NAME=value", shownCode(word)),
             exportHint(word, source.substr(word.size())));
    }
    leaveCommand();
    if (_failed)
        return itemOf(errorExpr());

    auto const isSingle = bindings.size() == 1;
    auto calls = std::vector<StmtPtr> {};
    auto names = std::vector<PatternPtr> {};
    auto values = std::vector<ExprPtr> {};
    for (auto& [range, name, value]: bindings)
    {
        // No code of the user is in the scope of these names.
        auto const valueName = std::format("value{}", names.size());
        names.push_back(make<Pattern>(range, NamePattern { .name = valueName }));
        auto callee = make<Expr>(range, BuiltinName { .name = "Env.set" });
        auto arguments = std::vector<ExprPtr> {};
        arguments.push_back(make<Expr>(range, StringLit { .value = std::move(name) }));
        arguments.push_back(isSingle ? std::move(value) : make<Expr>(range, Name { .name = valueName }));
        auto call =
            make<Expr>(range, Call { .callee = std::move(callee), .arguments = std::move(arguments) });
        if (isSingle)
            return itemOf(std::move(call));
        values.push_back(std::move(value));
        calls.push_back(make<Stmt>(range, ExprStmt { .expr = std::move(call) }));
    }
    auto const range = spanFrom(start);
    auto let = Let {
        .visibility = Visibility::Plain, .kind = LetKind::Plain, .recursion = Recursion::None, .bindings = {}
    };
    let.bindings.push_back({ .range = range,
                             .target = make<Pattern>(range, TuplePattern { .elements = std::move(names) }),
                             .parameters = {},
                             .type = nullptr,
                             .clauses = {},
                             .body = make<Expr>(range, Tuple { .elements = std::move(values) }) });
    calls.insert(calls.begin(), make<Stmt>(range, std::move(let)));
    return itemOf(make<Expr>(range, Block { .statements = std::move(calls) }));
}

/// Reads `NAME=value program …`, where only the first program gets the variables.
Parser::Item Parser::parseVariables()
{
    auto const start = peek().range;
    auto const nesting = Nesting { *this };
    returnToCommand();
    _layout.anchor = peek().serial;
    auto command = CommandExpr { .placement = {}, .env = parseAssignments(), .stages = {} };
    if (_failed)
        return itemOf(errorExpr());
    if (isAtPartEnd())
    {
        failAssignmentAlone(start, command.env.front().name);
        return itemOf(errorExpr());
    }
    checkVariablesOfFunction(start);
    auto const program = peek().range;
    command = readStages(std::move(command), {});
    checkVariablesOfStages(command, start, program);
    return finishCommand(start, std::move(command));
}

/// Fails because of a `NAME=value` without a command. In other shells that is a variable which programs do
/// not see.
/// @param start Where it starts.
/// @param name The first name.
void Parser::failAssignmentAlone(SourceRange const& start, std::string_view name)
{
    auto const source = shownCode(syntax::partOf(_cursor.restOfLine(start)));
    auto const isValue = _scope->meaningOf(name).origin == WordOrigin::User;
    fail(spanFrom(start),
         std::format("'{}=…' alone sets nothing", name),
         std::format("write export {} for a variable that programs see, or {} for a value of Endo",
                     source,
                     isValue ? std::format("{} <- …", name) : std::format("let {} = …", name)));
}

/// Fails if the program behind `NAME=value` has the name of a function of the user. In a shell, the function
/// would run.
/// @param start Where the first `NAME=value` starts.
void Parser::checkVariablesOfFunction(SourceRange const& start)
{
    constexpr auto Functions =
        std::to_array({ WordKind::Function, WordKind::UnitFunction, WordKind::VariadicFunction });
    if (!at(Token::Identifier))
        return;
    auto const name = std::string_view { peek().text };
    auto const meaning = _scope->meaningOf(name);
    if (meaning.origin != WordOrigin::User || !std::ranges::contains(Functions, meaning.kind))
        return;
    auto const line = _cursor.restOfLine(start);
    auto const variables = line.substr(0, line.size() - _cursor.restOfLine(peek().range).size());
    fail(peek().range,
         std::format("'{}' is a function, and only programs can have variables in front of them", name),
         std::format("write the variables into the function, or {}\"{}\" for the program",
                     start.line == peek().range.line ? shownCode(variables) : std::string_view {},
                     shownCode(name)));
}

/// Fails if the programs of a command that see its variables are others than in a shell, where only the
/// first one does.
/// @param command The command.
/// @param start Where the first `NAME=value` starts.
/// @param program Where the name of the first program starts.
void Parser::checkVariablesOfStages(CommandExpr const& command,
                                    SourceRange const& start,
                                    SourceRange const& program)
{
    if (_failed)
        return;
    // Whether a stage runs a program that sees the variables of the command.
    auto const seesVariables = [](Stage const& stage) {
        // The built-in command that runs an external program.
        constexpr auto Runner = std::string_view { "timeout" };
        auto const* const external = std::get_if<ProgramStage>(&stage);
        auto const* const builtin = external == nullptr ? nullptr : builtinOf(*external);
        return external != nullptr && (builtin == nullptr || builtin->name == Runner);
    };
    auto const line = _cursor.restOfLine(start);
    auto const isOneLine = start.line == program.line;
    auto const behind = isOneLine ? _cursor.restOfLine(program) : std::string_view {};
    auto const variables = shownCode(line.substr(0, isOneLine ? line.size() - behind.size() : 0));
    if (auto const* const builtin = builtinOf(std::get<ProgramStage>(command.stages.front()));
        !seesVariables(command.stages.front()))
    {
        auto const isShell = builtin->placement != CommandPlacement::Anywhere;
        fail(program,
             std::format("'{}' is built in and does not see variables in front of it", builtin->name),
             isShell ? std::string { "leave them out" }
                     : std::format("write {}\"{}\"{} for the program of this name",
                                   variables,
                                   builtin->name,
                                   shownCode(syntax::partOf(behind).substr(
                                       std::min(builtin->name.size(), syntax::partOf(behind).size())))));
        return;
    }
    auto const others = command.stages | std::views::drop(1);
    if (auto const other = std::ranges::find_if(others, seesVariables); other != others.end())
        fail(std::get<ProgramStage>(*other).program.range,
             std::format("this program would see '{}', too, which is only for the first one in other shells",
                         command.env.front().name),
             std::format("write env {}… for the first one alone, or & {{ {} = \"…\" }} … for all of them",
                         variables,
                         command.env.front().name));
}

/// Reads `exit` or `exit code`. Without a code it is that of the last part, as in every shell.
Parser::Item Parser::parseExit()
{
    auto const start = peek().range;
    auto callee = make<Expr>(start, BuiltinName { .name = "exit" });
    take();
    auto arguments = std::vector<ExprPtr> {};
    arguments.push_back(isAtPartEnd() ? make<Expr>(start, BuiltinName { .name = "Prompt.lastExitCode" })
                                      : parsePrefix());
    if (!_failed && !isAtPartEnd())
        fail(
            peek().range,
            std::format("'exit' takes one number, and nothing can follow it, but found {}", describe(peek())),
            "put a calculation in parentheses, as in exit (code + 1)");
    return itemOf(
        make<Expr>(spanFrom(start), Call { .callee = std::move(callee), .arguments = std::move(arguments) }));
}

} // namespace endo::frontend::syntax
