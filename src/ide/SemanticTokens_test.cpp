// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include <ide/SemanticTokens.hpp>
#include <ide/TestAnalysis.hpp>

using namespace endo::frontend;
using namespace endo::ide;
using endo::ide::testing::Workspace;

namespace
{

/// @return Each part with its kind and modifiers, as `f:x+*!`: `+` for a definition, `*` for an assignment
/// and
/// `!` for what is built in.
[[nodiscard]] std::string tokensOf(std::string const& source)
{
    // In the order of SemanticKind.
    constexpr auto Kinds = std::to_array<std::string_view>(
        { "key", "op", "comment", "str", "num", "var", "fun", "prop", "type", "case", "mod" });
    constexpr auto Modifiers = std::string_view { "+*!" };
    auto workspace = Workspace {};
    auto const analysis = workspace.analyzer().analyze("/p/t.endo", source);
    auto const& lines = analysis.lines();
    auto text = std::string {};
    for (auto const& [range, kind, modifiers]: semanticTokensOf(analysis))
    {
        auto const start = lines.offsetOf(startOf(range));
        text += std::format("{}{}:{}",
                            text.empty() ? "" : " ",
                            Kinds.at(static_cast<std::size_t>(kind)),
                            source.substr(start, lines.offsetOf(endOf(range)) - start));
        for (auto const bit: std::views::iota(0U, Modifiers.size()))
            if (((static_cast<unsigned>(modifiers) >> bit) & 1U) != 0)
                text += Modifiers.at(bit);
    }
    return text;
}

} // namespace

TEST_CASE("Tokens: names, words and signs", "[ide][tokens]")
{
    CHECK(tokensOf("let mut n = 1\nn <- n + 2 # two")
          == "key:let key:mut var:n+ op:= num:1 var:n* op:<- var:n op:+ num:2 comment:# two");
    CHECK(tokensOf("let f (x: i64) : i64 = println x")
          == "key:let fun:f+ var:x+ type:i64! type:i64! op:= fun:println! var:x");
}

TEST_CASE("Tokens: types and modules", "[ide][tokens]")
{
    CHECK(tokensOf("type S = A | B of i64") == "key:type type:S+ op:= case:A+ op:| case:B+ key:of type:i64!");
    CHECK(tokensOf("let id x = x\nlet x = Some (Option.map id None)")
          == "key:let fun:id+ var:x+ op:= var:x key:let var:x+ op:= case:Some! mod:Option! fun:map! fun:id "
             "case:None!");
}

TEST_CASE("Tokens: strings with values in them", "[ide][tokens]")
{
    CHECK(tokensOf("let a = \"é let\"") == "key:let var:a+ op:= str:\"é let\"");
    CHECK(tokensOf("let a = 1\nlet s = $\"n {a + 1} m\"")
          == "key:let var:a+ op:= num:1 key:let var:s+ op:= str:$\"n { var:a op:+ num:1 str:} m\"");
}

TEST_CASE("Tokens: commands", "[ide][tokens]")
{
    CHECK(tokensOf("let a = \"x\"\n& git log (a) let")
          == "key:let var:a+ op:= str:\"x\" op:& fun:git str:log var:a str:let");
}

TEST_CASE("Tokens: a comment over several lines, and a mistake", "[ide][tokens]")
{
    CHECK(tokensOf("(* a\nb *)\nlet x = 1") == "comment:(* a comment:b *) key:let var:x+ op:= num:1");
    CHECK(tokensOf("let = 1\nlet x = nothing") == "key:let op:= key:let var:x+ op:=");
}
