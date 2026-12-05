// SPDX-License-Identifier: Apache-2.0
#include <endo-language/lexer/ContextAwareTokenizer.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string_view>
#include <vector>

using endo::ClassifiedToken;
using endo::TokenCategory;
using endo::tokenizeWithContext;

namespace
{

/// Returns the category of the first token whose literal is @p literal, or Default if absent.
TokenCategory categoryOf(std::vector<ClassifiedToken> const& tokens, std::string_view literal)
{
    auto const it =
        std::ranges::find_if(tokens, [&](ClassifiedToken const& t) { return t.literal == literal; });
    REQUIRE(it != tokens.end());
    return it->category;
}

/// Returns the categories of all tokens of kind @p token, in source order.
std::vector<TokenCategory> categoriesOf(std::vector<ClassifiedToken> const& tokens, endo::Token token)
{
    auto result = std::vector<TokenCategory> {};
    for (auto const& t: tokens)
        if (t.token == token)
            result.push_back(t.category);
    return result;
}

} // namespace

TEST_CASE("ContextAwareTokenizer.env_block_single_binding", "[lexer]")
{
    auto const plain = tokenizeWithContext("& claude");
    auto const tokens = tokenizeWithContext(R"(& { JAMES = "x" } claude)");

    CHECK(categoryOf(tokens, "JAMES") == TokenCategory::Variable);
    CHECK(categoryOf(tokens, "x") == TokenCategory::String);
    CHECK(categoryOf(tokens, "claude") == categoryOf(plain, "claude"));
}

TEST_CASE("ContextAwareTokenizer.env_block_multiple_bindings", "[lexer]")
{
    auto const plain = tokenizeWithContext("& claude");
    for (auto const source: { std::string_view { R"(& { A = "x"; B = 1 } claude)" },
                              std::string_view { "& {\n    A = \"x\"\n    B = 1\n} claude" },
                              std::string_view { R"(echo hi; & { A = "x"; B = 1 } claude)" } })
    {
        INFO("Source: " << source);
        auto const tokens = tokenizeWithContext(source);
        CHECK(categoryOf(tokens, "A") == TokenCategory::Variable);
        CHECK(categoryOf(tokens, "B") == TokenCategory::Variable);
        CHECK(categoryOf(tokens, "claude") == categoryOf(plain, "claude"));
        // Both bindings are lexed in F# mode: the `=` signs are operators, the value a number.
        CHECK(categoriesOf(tokens, endo::Token::Equal)
              == std::vector { TokenCategory::Operator, TokenCategory::Operator });
        CHECK(categoriesOf(tokens, endo::Token::Number) == std::vector { TokenCategory::Number });
    }
}

TEST_CASE("ContextAwareTokenizer.env_block_does_not_leak_into_next_statement", "[lexer]")
{
    // The statement after a one-line block starts in shell mode again, so a builtin is a Function.
    auto const tokens = tokenizeWithContext("& { A = \"x\" } claude\ncd /tmp");
    CHECK(categoryOf(tokens, "cd") == TokenCategory::Function);
}

TEST_CASE("ContextAwareTokenizer.env_block_in_let_binding", "[lexer]")
{
    auto const plain = tokenizeWithContext("let out = & claude");
    auto const tokens = tokenizeWithContext(R"(let out = & { A = "x"; B = 1 } claude)");
    CHECK(categoryOf(tokens, "A") == TokenCategory::Variable);
    CHECK(categoryOf(tokens, "B") == TokenCategory::Variable);
    CHECK(categoriesOf(tokens, endo::Token::Number) == std::vector { TokenCategory::Number });
    CHECK(categoryOf(tokens, "claude") == categoryOf(plain, "claude"));
}

TEST_CASE("ContextAwareTokenizer.env_block_binding_named_like_builtin", "[lexer]")
{
    // A binding after `;` or a newline is still a binding, not a new shell statement whose first
    // word could be a builtin.
    for (auto const source: { std::string_view { R"(& { A = "x"; cd = 1 } claude)" },
                              std::string_view { "& {\n    A = \"x\"\n    cd = 1\n} claude" } })
    {
        INFO("Source: " << source);
        auto const tokens = tokenizeWithContext(source);
        CHECK(categoryOf(tokens, "cd") == TokenCategory::Variable);
    }
}
