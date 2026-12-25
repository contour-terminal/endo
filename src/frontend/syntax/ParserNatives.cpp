// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <frontend/syntax/Natives.hpp>
#include <frontend/syntax/Parser.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// How far to look for the `=` of a type: no name with parameters is longer.
    constexpr auto MaxHeadTokens = std::size_t { 64 };

    // These words have a meaning only in such files, so the table of words does not have them.
    constexpr auto ValWord = std::string_view { "val" };
    constexpr auto MarksWord = std::string_view { "marks" };
    constexpr auto GivesWord = std::string_view { "gives" };
    constexpr auto KeepsWord = std::string_view { "keeps" };
    constexpr auto NewWord = std::string_view { "new" };
    constexpr auto OnWord = std::string_view { "on" };
    constexpr auto NothingWord = std::string_view { "nothing" };
    constexpr auto SharedWord = std::string_view { "shared" };
    constexpr auto CrossesWord = std::string_view { "crosses" };
    constexpr auto ClosedWord = std::string_view { "closed" };
    constexpr auto ByWord = std::string_view { "by" };
} // namespace

NativesFile parseNatives(std::string source, std::string fileName, Diagnostics& diagnostics)
{
    return Parser { std::move(source), std::move(fileName), diagnostics }.parseNativesFile();
}

NativesFile Parser::parseNativesFile()
{
    auto file = NativesFile {};
    // No strings stand in these files.
    auto const ticks = TickScope { *this, TickMeaning::TypeName };
    readFirst();
    _layout = blockLayout();
    while (!at(Token::EndOfInput))
    {
        auto const statement = peek().serial;
        parseNativeItem(file);
        endStatement();
        if (_failed)
            std::ignore = recover(statement);
    }
    reportUnclosedComment();
    return file;
}

/// Reads one declaration and adds it to the file.
void Parser::parseNativeItem(NativesFile& file)
{
    if (peek().text == ValWord)
    {
        file.values.push_back(parseNativeValue());
    }
    else if (peek().word == Word::Gc && isFollowedBy(Follower::TypeWord))
    {
        auto const mark = peek().range;
        take();
        file.types.push_back(parseNativeType());
        file.types.back()->range = spanFrom(mark);
        std::get<TypeDecl>(file.types.back()->node).collected = mark;
    }
    else if (peek().word == Word::Own && isFollowedBy(Follower::TypeWord))
    {
        // One with a `=` in its line has visible parts.
        auto const line = std::views::iota(std::size_t { 3 }, MaxHeadTokens)
                          | std::views::transform([&](std::size_t each) { return _cursor.ahead(each); })
                          | std::views::take_while([&](auto const& token) { return !isBoundary(token); });
        if (std::ranges::any_of(line, [](auto const& token) { return token.kind == Token::Equal; }))
        {
            auto const mark = peek().range;
            take();
            file.types.push_back(parseNativeType());
            file.types.back()->range = spanFrom(mark);
            std::get<TypeDecl>(file.types.back()->node).owned = mark;
        }
        else
        {
            file.hiddenTypes.push_back(parseHiddenType());
        }
    }
    else if (peek().text == SharedWord && isFollowedBy(Follower::TypeWord))
    {
        file.hiddenTypes.push_back(parseHiddenType());
        file.hiddenTypes.back().isOwned = false;
    }
    else if (peek().word != Word::Type)
    {
        failExpected("'val' or 'type'");
    }
    else if (_cursor.ahead(2).text == ClosedWord)
    {
        file.closedTypes.push_back(parseClosedType());
    }
    else
    {
        file.types.push_back(parseNativeType());
    }
}

/// `val private name<'a: limit> : type marks kind, kind gives new keeps nothing`
NativeValue Parser::parseNativeValue()
{
    auto const opening = Opening { .text = ValWord, .range = peek().range };
    take();
    auto const isPrivate = peek().word == Word::Private && !isBoundary(peek());
    if (isPrivate)
        take();
    auto name = parseMemberName("the name of the function");
    auto parameters =
        at(Token::Less) && !isBoundary(peek()) ? parseTypeParameters() : std::vector<TypeParameter> {};
    if (!at(Token::Colon))
        failExpected("':' and a type", "after the name in", opening);
    auto type = parseTypeAnnotation();
    auto marks = std::vector<Identifier> {};
    if (peek().text == MarksWord && !isBoundary(peek()))
        do
        {
            take(); // the `marks` or `,`
            marks.push_back(parseIdentifier("a kind of mark"));
        } while (at(Token::Comma));
    auto gives = NativeGives::Unsure;
    if (peek().text == GivesWord && !isBoundary(peek()))
    {
        take();
        if (peek().text != NewWord && peek().text != OnWord)
            failExpected("'new' or 'on'");
        gives = peek().text == NewWord ? NativeGives::New : NativeGives::On;
        take();
    }
    auto keeps = std::optional<NativeKeeps> {};
    if (peek().text == KeepsWord && !isBoundary(peek()))
    {
        take();
        keeps = NativeKeeps::Arguments;
        if (peek().text == NothingWord && !isBoundary(peek()))
        {
            take();
            keeps = NativeKeeps::Nothing;
        }
    }
    auto const crosses = peek().text == CrossesWord && !isBoundary(peek());
    if (crosses)
        take();
    return { .range = spanFrom(opening.range),
             .name = std::move(name),
             .parameters = std::move(parameters),
             .type = std::move(type),
             .marks = std::move(marks),
             .gives = gives,
             .keeps = keeps,
             .runsOn = crosses ? RunsOn::OtherThreads : RunsOn::ThisThread,
             .visibility = isPrivate ? Visibility::Private : Visibility::Plain };
}

/// `type Name closed by function`
ClosedType Parser::parseClosedType()
{
    auto const start = peek().range;
    take();
    auto name = parseIdentifier("the name of the type");
    auto closedBy = parseClosedBy();
    return { .range = spanFrom(start), .name = std::move(name), .closedBy = std::move(closedBy) };
}

/// `closed by function`
Identifier Parser::parseClosedBy()
{
    take(); // the `closed`
    if (peek().text != ByWord)
        failExpected("'by' and the function that closes it");
    take();
    return parseMemberName("the function that closes it");
}

/// `own type Name<'a>` or `shared type Name<'a>`, also with `closed by function`
HiddenType Parser::parseHiddenType()
{
    auto const start = peek().range;
    take(); // the `own` or `shared`
    take(); // the `type`
    auto name = parseIdentifier("the name of the type");
    auto parameters =
        at(Token::Less) && !isBoundary(peek()) ? parseTypeParameters() : std::vector<TypeParameter> {};
    auto closedBy = std::optional<Identifier> {};
    if (peek().text == ClosedWord && !isBoundary(peek()))
        closedBy = parseClosedBy();
    return { .range = spanFrom(start),
             .name = std::move(name),
             .parameters = std::move(parameters),
             .closedBy = std::move(closedBy) };
}

/// `type Module.Name = …`; in other files a type has no module in its name.
StmtPtr Parser::parseNativeType()
{
    auto const opening = Opening { .text = "type", .range = peek().range };
    take();
    return parseTypeDecl(opening, parseMemberName("the name of the type")).stmt;
}

/// A name with the modules in front of it.
/// @param what What it names, for an error.
Identifier Parser::parseMemberName(std::string_view what)
{
    auto const start = peek().range;
    if (!peek().isName() || isBoundary(peek()))
        failExpected(what);
    auto name = parseDottedName();
    return { .range = spanFrom(start), .name = std::move(name) };
}

} // namespace endo::frontend::syntax
