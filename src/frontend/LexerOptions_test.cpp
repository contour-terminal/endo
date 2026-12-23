// SPDX-License-Identifier: Apache-2.0
// The options of the lexer that the strict front end relies on.
#include <endo-language/lexer/Lexer.hpp>

#include <catch2/catch_test_macros.hpp>

#include <memory>
#include <string>
#include <utility>

using endo::Lexer;
using endo::LexerStart;
using endo::TickMeaning;
using endo::Token;

namespace
{

/// A lexer that starts in F# mode, as the strict front end does.
/// @param text The text to lex.
[[nodiscard]] Lexer fsharpLexer(std::string text)
{
    return Lexer { std::make_unique<endo::StringSource>(std::move(text)), false, LexerStart::FSharp };
}

/// Reads the next token and checks it.
void expectNext(Lexer& lexer, Token token, std::string const& literal)
{
    lexer.nextToken();
    CHECK(lexer.currentToken() == token);
    CHECK(lexer.currentLiteral() == literal);
}

} // namespace

TEST_CASE("LexerStart.FSharp reads the first token in F# mode", "[frontend][lexer]")
{
    auto lexer = fsharpLexer("a + b");
    CHECK(lexer.inFSharpMode());
    CHECK(lexer.currentToken() == Token::Identifier);
    CHECK(lexer.currentLiteral() == "a");
    lexer.nextToken();
    CHECK(lexer.currentToken() == Token::Plus);
    expectNext(lexer, Token::Identifier, "b");
    lexer.nextToken();
    CHECK(lexer.currentToken() == Token::EndOfInput);
}

TEST_CASE("LexerStart.FSharp applies to a first token that shell mode reads differently", "[frontend][lexer]")
{
    CHECK(fsharpLexer("+").currentToken() == Token::Plus);
    CHECK(Lexer { std::make_unique<endo::StringSource>("+") }.currentToken() == Token::Identifier);
}

TEST_CASE("TickMeaning.Guess is the default", "[frontend][lexer]")
{
    auto lexer = fsharpLexer("x 'n 'abc' 'hello world'");
    expectNext(lexer, Token::TypeVar, "n");
    expectNext(lexer, Token::String, "abc");
    expectNext(lexer, Token::TypeVar, "hello");
}

TEST_CASE("TickMeaning.String reads every tick as the start of a string", "[frontend][lexer]")
{
    auto lexer = fsharpLexer("x 'hello world' 'n'");
    lexer.setTickMeaning(TickMeaning::String);
    expectNext(lexer, Token::String, "hello world");
    expectNext(lexer, Token::String, "n");
    lexer.nextToken();
    CHECK(lexer.currentToken() == Token::EndOfInput);
}

TEST_CASE("LexerOptions sets the tick meaning of the first token", "[frontend][lexer]")
{
    auto lexer = Lexer { std::make_unique<endo::StringSource>("'hello world' 'n'"),
                         { .start = LexerStart::FSharp, .tickMeaning = TickMeaning::String } };
    CHECK(lexer.currentToken() == Token::String);
    CHECK(lexer.currentLiteral() == "hello world");
    expectNext(lexer, Token::String, "n");
}

TEST_CASE("TickMeaning.String reports an unterminated string", "[frontend][lexer]")
{
    auto lexer = fsharpLexer("x 'n");
    lexer.setTickMeaning(TickMeaning::String);
    lexer.nextToken();
    CHECK(lexer.currentToken() == Token::Invalid);
}

TEST_CASE("TickMeaning.TypeName reads a tick as a type name", "[frontend][lexer]")
{
    auto lexer = fsharpLexer("x 'n, 'a1_b>");
    lexer.setTickMeaning(TickMeaning::TypeName);
    expectNext(lexer, Token::TypeVar, "n");
    lexer.nextToken();
    CHECK(lexer.currentToken() == Token::Comma);
    expectNext(lexer, Token::TypeVar, "a1_b");
    lexer.nextToken();
    CHECK(lexer.currentToken() == Token::Greater);
}

TEST_CASE("TickMeaning.TypeName does not look for a closing quote", "[frontend][lexer]")
{
    auto lexer = fsharpLexer("x 'n' y");
    lexer.setTickMeaning(TickMeaning::TypeName);
    expectNext(lexer, Token::TypeVar, "n");
    lexer.nextToken();
    CHECK(lexer.currentToken() == Token::Invalid); // the second tick opens nothing that closes
}

TEST_CASE("A tick meaning leaves shell mode alone", "[frontend][lexer]")
{
    auto lexer = Lexer { std::make_unique<endo::StringSource>("echo 'n'") };
    lexer.setTickMeaning(TickMeaning::TypeName);
    expectNext(lexer, Token::String, "n");
}

TEST_CASE("A tick meaning applies from the next token that is read from the source", "[frontend][lexer]")
{
    auto lexer = fsharpLexer("x 'a 'b 'c'");
    expectNext(lexer, Token::TypeVar, "a");

    SECTION("the current token keeps what it was read as")
    {
        lexer.setTickMeaning(TickMeaning::String);
        CHECK(lexer.currentToken() == Token::TypeVar);
        CHECK(lexer.currentLiteral() == "a");
        expectNext(lexer, Token::String, "b ");
    }

    SECTION("a pushed back token keeps what it was read as")
    {
        lexer.pushBackToken(Token::Identifier, "y");
        lexer.setTickMeaning(TickMeaning::String);
        expectNext(lexer, Token::TypeVar, "a");
        expectNext(lexer, Token::String, "b ");
    }

    SECTION("and can be changed back")
    {
        lexer.setTickMeaning(TickMeaning::TypeName);
        expectNext(lexer, Token::TypeVar, "b");
        lexer.setTickMeaning(TickMeaning::Guess);
        expectNext(lexer, Token::String, "c");
    }
}
