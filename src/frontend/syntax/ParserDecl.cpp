// SPDX-License-Identifier: Apache-2.0
// Declarations.
#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/Utf8.hpp>
#include <frontend/catalogue/BuiltinCommands.hpp>
#include <frontend/syntax/CommandWord.hpp>
#include <frontend/syntax/DroppedSyntax.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/PromptText.hpp>
#include <frontend/syntax/ShellText.hpp>
#include <frontend/syntax/Table.hpp>
#include <frontend/syntax/TextFunctions.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// The words of `closed by`. Both are names elsewhere.
    constexpr auto ClosedWord = std::string_view { "closed" };
    constexpr auto ByWord = std::string_view { "by" };

    /// @return Whether a word is a path that cannot be the start of an operand.
    [[nodiscard]] constexpr bool startsPath(std::string_view word) noexcept
    {
        return word == "~" || word.starts_with("~/") || word.starts_with("./") || word.starts_with("../");
    }

    /// @return Whether a word is a path such as `/usr`. It could also be a division.
    [[nodiscard]] constexpr bool startsAbsolutePath(std::string_view word) noexcept
    {
        return word.size() > 1 && word.front() == '/' && isLetter(word[1]);
    }

    /// @return Whether a word is an option such as `--all`.
    [[nodiscard]] constexpr bool isLongOption(std::string_view word) noexcept
    {
        return word.size() > 2 && word.starts_with("--") && isLetter(word[2]);
    }

    /// @return Whether a word behind a name is more likely an argument of a command than a part of an
    ///         expression: `-l`, `/usr`, `*.txt`, `NAME=value` and the like.
    [[nodiscard]] bool isArgumentOfCommand(std::string_view word) noexcept
    {
        auto const isOption = word.size() > 1 && word.front() == '-' && isLetter(word[1]);
        auto const equal = word.find('=');
        auto const isAssignment = equal != std::string_view::npos && equal > 0 && equal + 1 < word.size()
                                  && word[equal + 1] != '=' && isNameText(word.substr(0, equal));
        return isOption || isAssignment || startsAbsolutePath(word) || word.starts_with("*.");
    }

    /// Whether a kind of statement can stand in a module.
    template <typename Node>
    inline constexpr bool IsModuleMember =
        std::is_same_v<Node, Let> || std::is_same_v<Node, PropertyDecl> || std::is_same_v<Node, TypeDecl>
        || std::is_same_v<Node, ModuleDecl> || std::is_same_v<Node, ImportStmt>
        || std::is_same_v<Node, OpenStmt> || std::is_same_v<Node, ErrorStmt>;

    /// @return The words of a line, which blanks divide.
    [[nodiscard]] std::vector<std::string_view> wordsOf(std::string_view line)
    {
        return line | std::views::split(' ')
               | std::views::transform([](auto&& word) { return std::string_view { word }; })
               | std::views::filter([](std::string_view word) { return !word.empty(); })
               | std::ranges::to<std::vector>();
    }
} // namespace

/// How the word that starts a declaration is read, and what has to follow it.
struct Parser::DeclarationRule
{
    Word word;               ///< The word.
    Follower follower;       ///< What has to follow; else the word is an ordinary name.
    Item (Parser::*parse)(); ///< Reads the declaration.
};

/// @return How the declaration at the current token is read, or null if there is none. Those that start
///         with `let` are not in the table.
Parser::DeclarationRule const* Parser::findDeclaration()
{
    static constexpr auto Rules = std::array {
        DeclarationRule {
            .word = Word::Type, .follower = Follower::Anything, .parse = &Parser::parseTypeDecl },
        DeclarationRule {
            .word = Word::Gc, .follower = Follower::TypeWord, .parse = &Parser::parseMarkedType },
        DeclarationRule {
            .word = Word::Own, .follower = Follower::TypeWord, .parse = &Parser::parseMarkedType },
        DeclarationRule {
            .word = Word::Import, .follower = Follower::CapitalizedName, .parse = &Parser::parseImport },
        DeclarationRule {
            .word = Word::Open, .follower = Follower::CapitalizedName, .parse = &Parser::parseOpen },
        DeclarationRule {
            .word = Word::Module, .follower = Follower::CapitalizedName, .parse = &Parser::parseModuleDecl },
        DeclarationRule {
            .word = Word::Assert, .follower = Follower::Operand, .parse = &Parser::parseAssert },
        DeclarationRule {
            .word = Word::Assume, .follower = Follower::Operand, .parse = &Parser::parseAssume },
    };

    auto const* const rule = findRow(Rules, peek().word, &DeclarationRule::word);
    return rule != nullptr && isFollowedBy(rule->follower) ? rule : nullptr;
}

/// @return Whether something stands behind the current token on the same line.
bool Parser::isFollowedBy(Follower follower)
{
    if (follower == Follower::Anything)
        return true;
    auto const& next = _cursor.next();
    if (follower == Follower::Operand)
        return startsOperand(next);
    if (follower == Follower::TypeWord)
        return next.word == Word::Type && !next.isFirstOnLine;
    // An `as` is no name, but it is meant as one, which is an error of its own.
    auto const isName =
        next.word == Word::As || (next.isName() && (follower == Follower::Name || isCapitalized(next.text)));
    return isName && !next.isFirstOnLine;
}

/// @return Whether the statement that starts at the current token is a command without its `&`, for certain.
/// If it
///         can also be a call, as `git status` can, that depends on the names, which are not known here.
bool Parser::startsWithCommand() const noexcept
{
    auto const& token = peek();
    if (!token.isFirstOnLine || !_cursor.isAtLineStart())
        return false;
    auto rest = _cursor.restOfLine(token.range);
    auto const nextWord = [&rest] {
        auto const word = rest.substr(0, rest.find_first_of(" \t"));
        rest.remove_prefix(word.size());
        rest.remove_prefix(std::min(rest.find_first_not_of(" \t"), rest.size()));
        return word;
    };
    auto const first = nextWord();
    // A division has something in front of it, so a slash at the start of a statement can only be a path.
    if (startsPath(first) || startsAbsolutePath(first))
        return true;
    if (!token.isName() || first != token.text)
        return false;

    // In a function, `f -x` or `a /b` can be its result. In the first column such a value has no use.
    auto const isUnused = _layout.surrounding == Surrounding::Statement && _layout.blockColumn == 1;
    auto isBehindGreater = false;
    while (!rest.empty())
    {
        auto const word = nextWord();
        if (std::exchange(isBehindGreater, word == ">") && word.starts_with(">("))
            return true;
        if (startsPath(word) || isLongOption(word) || (word == ".." && rest.empty())
            || (isUnused && isArgumentOfCommand(word)))
            return true;
        if (word != ">" && !isNameText(word))
            return false;
    }
    return false;
}

/// Fails if a function of the library starts the statement, and a path without quotes follows it.
/// @return Whether it did.
bool Parser::failBareText()
{
    auto const& token = peek();
    if (!std::ranges::contains(TextFunctions, token.text))
        return false;
    auto text = _cursor.restOfLine(token.range).substr(token.text.size());
    text.remove_prefix(std::min(text.find_first_not_of(" \t"), text.size()));
    auto const word = text.substr(0, text.find_first_of(" \t"));
    if (!startsPath(word) && !startsAbsolutePath(word) && !word.starts_with("*."))
        return false;
    fail(token.range,
         std::format("'{}' is a function, and a text behind it needs quotes", token.text),
         textHint(token.text, text));
    return true;
}

/// Fails if a file has a line of a shell that would be read as something else: a function of a shell, a
/// here-document of a command without `&`, or `bind` with a key.
/// @return Whether it did.
bool Parser::failLineOfShell()
{
    auto const& token = peek();
    if (!token.isFirstOnLine || !_cursor.isAtLineStart() || !token.isName())
        return false;
    auto const line = _cursor.restOfLine(token.range);
    if (auto const* const dropped = findDropped(line);
        dropped != nullptr && dropped->where == DroppedIn::Everywhere)
    {
        auto const subject = droppedSubject(*dropped, line);
        fail(token.range, filled(dropped->message, subject), filled(dropped->hint, subject));
        return true;
    }

    auto const words = wordsOf(line);
    // `f <<g` in the middle of a line could join two functions.
    auto last = words.back();
    if (words.size() > 1 && last.starts_with("<<"))
    {
        last.remove_prefix(last.starts_with("<<-") ? 3 : 2);
        auto const isQuoted =
            last.size() > 2 && (last.front() == '\'' || last.front() == '"') && last.back() == last.front();
        if (isVariableName(isQuoted ? last.substr(1, last.size() - 2) : last))
        {
            fail(token.range, std::string { NoHereDocument }, std::string { InputHint });
            return true;
        }
    }

    constexpr auto Modifiers = std::to_array<std::string_view>({ "ctrl+", "alt+", "shift+" });
    auto const isKey = words.size() > 1 && std::ranges::any_of(Modifiers, [&](std::string_view modifier) {
                           return words[1].starts_with(modifier);
                       });
    if (words.front() == "bind" && isKey)
    {
        fail(token.range,
             "'bind' is only available at the prompt",
             std::format(R"(write (Shell.bind "{}" "{}")? in init.endo)",
                         shownCode(words[1]),
                         words.size() > 2 ? shownCode(words[2]) : std::string_view { "yank" }));
        return true;
    }
    return false;
}

/// Fails if the current token starts something that cannot stand where a statement starts.
void Parser::inspectStatementStart()
{
    auto const& token = peek();
    if (_dialect != Dialect::Prompt && failLineOfShell())
        return;
    auto const isCommand = startsWithCommand();
    if (token.word == Word::Export && (isCommand || isFollowedBy(Follower::Name)))
        fail(token.range,
             "'export' is not available in files",
             exportInFileHint(withoutBlanks(_cursor.restOfLine(token.range).substr(token.text.size()))));
    if (isCommand && failForeignCommand())
        return;
    // Such as `history -c`. With other arguments, it depends on the names in scope. A sourced file has rules
    // of its own.
    if (auto const* const builtin = isCommand ? findBuiltinCommand(token.text) : nullptr;
        _dialect != Dialect::Prompt && builtin != nullptr && builtin->use == CommandUse::PromptOnly
        && builtin->name != "source")
    {
        auto hint = std::string {};
        if (token.text == "bind")
            hint = bindInFileHint(wordsOf(_cursor.restOfLine(token.range)) | std::views::drop(1)
                                  | std::ranges::to<std::vector>());
        fail(token.range, std::format("'{}' is only available at the prompt", token.text), std::move(hint));
        return;
    }
    if (isCommand && !failBareText())
        fail(token.range,
             _dialect == Dialect::Prompt ? "inside of a construct, commands start with '&'"
                                         : "commands in files start with '&'",
             "write & in front of it; to subtract, put spaces on both sides of the '-'");
    // Here also a word in the middle of a line would not be a name.
    if (isClauseWord(token) && (startsClause(token) || hasOperandBehind()))
        failClause(ClausePlace::Elsewhere);
}

Parser::Item Parser::parseDeclaration(DeclarationRule const& rule)
{
    return (this->*rule.parse)();
}

/// `import Name`
Parser::Item Parser::parseImport()
{
    auto const start = peek().range;
    take();
    auto module = parseModuleName("import");
    return itemOf(make<Stmt>(spanFrom(start), ImportStmt { .module = std::move(module) }));
}

/// `open Name` or `open Name with (a, b)`
Parser::Item Parser::parseOpen()
{
    auto const start = peek().range;
    take();
    auto statement = OpenStmt { .module = parseModuleName("open"), .names = {} };
    if (peek().word == Word::With && !isBoundary(peek()))
    {
        take();
        auto const opening = Opening { .text = "(", .range = peek().range };
        if (!at(Token::RndOpen))
            failExpected("names in parentheses", "write: open Math with (square, cube)");
        auto const scope = LayoutScope { *this, bracketLayout(Semicolon::EndsElement) };
        do
        {
            take(); // the `(` or `,`
            statement.names.push_back(parseIdentifier("a name"));
        } while (at(Token::Comma));
        expect(Token::RndClose, "to close", opening);
    }
    return itemOf(make<Stmt>(spanFrom(start), std::move(statement)));
}

/// `module Name =` and definitions below it
Parser::Item Parser::parseModuleDecl()
{
    auto const nesting = Nesting { *this };
    auto const opening = Opening { .text = "module", .range = peek().range };
    take();
    auto name = parseIdentifier("the name of the module");
    expect(Token::Equal, "after the name in", opening);
    auto body = parseModuleBody(opening);
    return itemOf(
        make<Stmt>(spanFrom(opening.range), ModuleDecl { .name = std::move(name), .body = std::move(body) }));
}

/// Reads the definitions in a module.
/// @param opening The `module`.
ExprPtr Parser::parseModuleBody(Opening const& opening)
{
    // If the module is a member of the file or of another module, a mistake in it ends only one of its own.
    auto const isMember = _layout.column == _memberColumns.back();
    if (isMember && peek().isFirstOnLine && !at(Token::EndOfInput)
        && peek().layoutColumn > _layout.blockColumn)
        return parseMembers();

    auto body = parseBody("=", opening);
    if (auto const* const block = std::get_if<Block>(&body->node))
        for (auto const& statement: block->statements)
            failOtherStatement(*statement);
    else
        failNoDefinition(body->range);
    return body;
}

/// Reads definitions that begin a line in the column of the current token, and goes on behind mistakes.
ExprPtr Parser::parseMembers()
{
    // One level more than for other statements: a module in another one is two levels below it.
    auto const nesting = Nesting { *this };
    auto const scope = LayoutScope { *this, blockLayout() };
    auto const placeholders = _placeholders;
    auto const start = peek().range;
    auto statements = std::vector<StmtPtr> {};
    _memberColumns.push_back(_layout.column);
    do
    {
        auto const statement = peek().serial;
        statements.push_back(toStatement(parseItem()));
        failOtherStatement(*statements.back());
        endStatement();
        if (_failed)
            recoverIn(statements, statement);
        _isQuiet = false;
        _placeholders = placeholders;
    } while (!at(Token::EndOfInput) && !isBehindModule());
    _memberColumns.pop_back();
    return make<Expr>(spanFrom(start),
                      Block { .style = BlockStyle::Layout, .statements = std::move(statements) });
}

/// @return Whether the current token begins a line that ends the current module: one in the column of a
///         statement around it, or further left. A line between the two columns is a mistake in the module.
bool Parser::isBehindModule() const noexcept
{
    auto const count = _memberColumns.size();
    return count > 1 && peek().isFirstOnLine && peek().layoutColumn <= _memberColumns[count - 2];
}

/// Fails if a statement in a module is no definition.
void Parser::failOtherStatement(Stmt const& statement)
{
    auto const isDefinition =
        std::visit([]<typename Node>(Node const& /*node*/) { return IsModuleMember<Node>; }, statement.node);
    if (!isDefinition)
        failNoDefinition(statement.range);
}

/// Fails because something in a module is no definition.
void Parser::failNoDefinition(SourceRange range)
{
    fail(range, "a module contains only definitions", "give the value a name with 'let'");
}

/// `assert condition`
Parser::Item Parser::parseAssert()
{
    auto const start = peek().range;
    take();
    auto const scope = LayoutScope { *this, _layout };
    auto condition = parseOperators(Precedence::Pipe);
    return itemOf(make<Stmt>(spanFrom(start), Assert { .condition = std::move(condition) }));
}

/// `assume condition because "reason"`
Parser::Item Parser::parseAssume()
{
    static constexpr auto Hint = std::string_view { "write: assume condition because \"reason\"" };
    auto const opening = Opening { .text = "assume", .range = peek().range };
    take();
    auto condition = ExprPtr {};
    {
        auto layout = _layout;
        layout.terminator = Terminator::Because;
        auto const scope = LayoutScope { *this, layout };
        condition = parseOperators(Precedence::Pipe);
    }
    expectWord(Word::Because, "because", "after the condition of", opening, Hint);
    if (!at(Token::String) && !at(Token::DblQuoteStart))
        failExpected("a reason in quotes after 'because'", Hint);
    auto reason = parsePlainString();
    return itemOf(make<Stmt>(spanFrom(opening.range),
                             Assume { .condition = std::move(condition), .reason = std::move(reason) }));
}

/// Reads the name of a module, which can have several parts. It cannot get another one.
/// @param statement The word in front of it.
Identifier Parser::parseModuleName(std::string_view statement)
{
    auto const start = peek().range;
    failReservedAs();
    auto name = parseDottedName();
    if (peek().word == Word::As && !isBoundary(peek()))
        fail(peek().range,
             std::format("'as' is not available in '{}'", statement),
             "write 'open M with (…)' for some of the names, or use the full name of the module");
    return { .range = spanFrom(start), .name = std::move(name) };
}

/// Reads a name.
/// @param what What is expected, such as `the name of the type`.
Identifier Parser::parseIdentifier(std::string_view what)
{
    failReservedAs();
    if (!peek().isName() || isBoundary(peek()))
        failExpected(what);
    auto identifier = Identifier { .range = peek().range, .name = peek().text };
    take();
    return identifier;
}

/// `type Name<'a> = … where condition`
Parser::Item Parser::parseTypeDecl()
{
    auto const opening = Opening { .text = "type", .range = peek().range };
    take();
    return parseTypeDecl(opening, parseIdentifier("the name of the type"));
}

/// `gc type Name<'a> = …` or `own type Name<'a> = …`
Parser::Item Parser::parseMarkedType()
{
    auto const mark = peek().range;
    auto const isOwned = peek().word == Word::Own;
    take();
    auto item = parseTypeDecl();
    item.stmt->range = spanFrom(mark);
    auto& declaration = std::get<TypeDecl>(item.stmt->node);
    (isOwned ? declaration.owned : declaration.collected) = mark;
    return item;
}

/// Reads what stands behind the name of a type.
/// @param opening The word `type`.
/// @param name The name.
Parser::Item Parser::parseTypeDecl(Opening const& opening, Identifier name)
{
    auto const ticks = TickScope { *this, TickMeaning::TypeName };
    auto declaration = TypeDecl { .name = std::move(name),
                                  .parameters = {},
                                  .definition = {},
                                  .condition = {},
                                  .collected = {},
                                  .owned = {},
                                  .closing = {} };
    if (at(Token::Less) && !isBoundary(peek()))
        declaration.parameters = parseTypeParameters();
    if (peek().text == ClosedWord && _cursor.next().text == ByWord && !isBoundary(peek()))
        declaration.closing = parseClosing();
    expect(Token::Equal, "after the name in", opening);

    if (startsUnion())
        declaration.definition = parseUnionDecl();
    else if (at(Token::BraceOpen) && !isBoundary(peek()))
        declaration.definition = parseRecordDecl();
    else
        declaration.definition = parseAliasDecl();
    if (peek().word == Word::Where && !isBoundary(peek()))
    {
        auto const* const alias = std::get_if<AliasDecl>(&declaration.definition);
        declaration.condition = parseTypeCondition(alias != nullptr ? alias->type.get() : nullptr);
    }
    if (auto const* const alias = std::get_if<AliasDecl>(&declaration.definition);
        alias != nullptr && !declaration.condition)
        fail(alias->type->range,
             "an alias needs a condition",
             std::format("write: type {} = … where self > 0, or use the other type itself",
                         declaration.name.name));
    return itemOf(make<Stmt>(spanFrom(opening.range), std::move(declaration)));
}

/// `closed by Connection.close`
ExprPtr Parser::parseClosing()
{
    take(); // the `closed`
    take(); // the `by`
    if (!peek().isName() || isBoundary(peek()))
        failExpected("the name of a function behind 'closed by'");
    auto const start = peek().range;
    auto name = make<Expr>(start, Name { .name = peek().text });
    take();
    while (at(Token::Dot) && _cursor.next().isName())
    {
        take();
        auto part = peek().text;
        take();
        name = make<Expr>(
            spanFrom(start),
            Field { .base = std::move(name), .name = std::move(part), .access = FieldAccess::Direct });
    }
    return name;
}

/// `<'a, 'n: bigint>`
std::vector<TypeParameter> Parser::parseTypeParameters()
{
    auto const opening = Opening { .text = "<", .range = peek().range };
    auto const scope = LayoutScope { *this, bracketLayout(Semicolon::EndsElement) };
    auto parameters = std::vector<TypeParameter> {};
    do
    {
        take(); // the `<` or `,`
        auto const start = peek().range;
        if (!at(Token::TypeVar))
            failExpected("a type parameter such as 'a");
        auto name = peek().text;
        take();
        auto type = at(Token::Colon) ? parseTypeAnnotation() : TypePtr {};
        parameters.push_back({ .range = spanFrom(start), .name = std::move(name), .type = std::move(type) });
    } while (at(Token::Comma));
    if (!_failed)
        _cursor.splitAngle();
    expect(Token::Greater, "to close", opening);
    return parameters;
}

/// `{ x: i64; y: i64 }`
RecordDecl Parser::parseRecordDecl()
{
    auto const opening = Opening { .text = "{", .range = peek().range };
    auto const outside = LayoutScope { *this, bracketLayout(Semicolon::EndsElement) };
    take();
    auto record = RecordDecl {};
    {
        auto const scope = LayoutScope { *this, fieldLayout(Semicolon::EndsElement) };
        while (!at(Token::BraceClose) && !_failed)
        {
            _layout.anchor = peek().serial;
            auto const changing = peek().word == Word::Mut ? std::optional { peek().range } : std::nullopt;
            if (changing)
                take();
            auto const start = peek().range;
            if (!at(Token::Identifier))
                failExpected("the name of a field");
            auto name = peek().text;
            take();
            if (!at(Token::Colon))
                failExpected("':' and a type after the name of a field");
            auto type = parseTypeAnnotation();
            record.fields.push_back({ .range = spanFrom(start),
                                      .name = std::move(name),
                                      .type = std::move(type),
                                      .changing = changing });
            if (!endField())
                break;
        }
    }
    if (record.fields.empty())
        failExpected("the name of a field");
    expect(Token::BraceClose,
           "to close",
           opening,
           at(Token::Comma) ? "the fields of a record are separated by ';'" : "write a field as name: type");
    return record;
}

/// @return Whether the cases of a union follow. The `|` in front of the first one can be left out: an alias
///         has neither an `of` nor a `|` behind its type.
bool Parser::startsUnion()
{
    if (!continuesConstruct(peek()))
        return false;
    auto const& next = _cursor.next();
    return at(Token::Pipe)
           || (peek().isName() && isCapitalized(peek().text)
               && (next.word == Word::Of || next.kind == Token::Pipe));
}

/// `| Circle of radius: f64 | Empty`, also without the first `|`
UnionDecl Parser::parseUnionDecl()
{
    auto declaration = UnionDecl {};
    while (declaration.cases.empty() || (at(Token::Pipe) && continuesConstruct(peek())))
    {
        auto const start = peek().range;
        if (at(Token::Pipe))
            take();
        auto name = parseIdentifier("the name of a case");
        if (!isCapitalized(name.name))
            fail(name.range,
                 "the name of a case starts with a capital letter",
                 "otherwise a pattern with it would name a value");
        auto parts = std::vector<FieldDecl> {};
        if (peek().word == Word::Of && !isBoundary(peek()))
            parts = parseCaseParts();
        declaration.cases.push_back(
            { .range = spanFrom(start), .name = std::move(name), .parts = std::move(parts) });
    }
    return declaration;
}

/// `of width: f64 * height: f64`
std::vector<FieldDecl> Parser::parseCaseParts()
{
    auto parts = std::vector<FieldDecl> {};
    do
    {
        take(); // the `of` or `*`
        auto const start = peek().range;
        auto const isNamed = peek().isName() && !isBoundary(peek()) && _cursor.next().kind == Token::Colon;
        auto name = std::string {};
        if (isNamed)
        {
            name = peek().text;
            take();
            take();
        }
        auto type = parseTypePrimary();
        parts.push_back({ .range = spanFrom(start), .name = std::move(name), .type = std::move(type) });
        if (isNamed == parts.front().name.empty())
            fail(start, "either all parts of a case have names, or none has");
    } while (at(Token::Star) && !isBoundary(peek()));
    // A `where` on a line of its own is about the whole union.
    if (!peek().isFirstOnLine)
        failInnerType("in a case");
    return parts;
}

/// Reads another type, without its condition.
AliasDecl Parser::parseAliasDecl()
{
    auto const start = peek().range;
    auto [passing, type] = parseUnconditionedType();
    failMisplacedPassing(passing, start);
    if ((at(Token::Pipe) && continuesConstruct(peek())) || atWord(Word::Of))
        fail(start, "each case of a union starts with a '|'", "write: type Color = | Red | Green");
    return { .type = std::move(type) };
}

} // namespace endo::frontend::syntax
