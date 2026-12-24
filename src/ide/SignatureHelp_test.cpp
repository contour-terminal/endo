// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>
#include <string_view>
#include <vector>

#include <ide/SignatureHelp.hpp>
#include <ide/TestAnalysis.hpp>

using namespace endo::frontend;
using namespace endo::ide;
using endo::ide::testing::marked;
using endo::ide::testing::Workspace;

namespace
{

/// @return The function around the `^`, with the parameter there between `[` and `]`.
[[nodiscard]] std::string helpAt(std::string_view text, EffectChecks effects = EffectChecks::Off)
{
    auto workspace = Workspace { {}, effects };
    auto const [source, position] = marked(text);
    auto const help = signatureHelpAt(SourceLines { source }, position, [&](std::string changed) {
        return std::optional { workspace.analyzer().analyze("/p/t.endo", std::move(changed)) };
    });
    if (!help)
        return "nothing";
    auto label = help->label;
    if (help->active)
    {
        auto const [start, length] = help->parameters.at(*help->active);
        label.insert(start + length, "]").insert(start, "[");
    }
    return label + (help->text.empty() ? "" : "\n" + help->text);
}

constexpr auto Add = std::string_view { "/// Adds.\nlet add (a: i64) (b: str) : i64 = a\n" };

[[nodiscard]] std::string withAdd(std::string_view text)
{
    return helpAt(std::string { Add }.append(text));
}

} // namespace

TEST_CASE("Signature: the parameter that is written", "[ide][signature]")
{
    CHECK(withAdd("let x = add ^") == "add [(a: i64)] (b: str) : i64\nAdds.");
    CHECK(withAdd("let x = add 1^") == "add [(a: i64)] (b: str) : i64\nAdds.");
    CHECK(withAdd("let x = add 1 ^") == "add (a: i64) [(b: str)] : i64\nAdds.");
    CHECK(withAdd("let x = add 1 \"a\" ^") == "add (a: i64) (b: str) : i64\nAdds.");
    CHECK(withAdd("let x = add (add ^) \"a\"") == "add [(a: i64)] (b: str) : i64\nAdds.");
    CHECK(withAdd("let x = add (1 + 2^) \"a\"") == "add [(a: i64)] (b: str) : i64\nAdds.");
}

TEST_CASE("Signature: no call", "[ide][signature]")
{
    CHECK(withAdd("let x = ad^d 1 \"a\"") == "nothing");
    CHECK(withAdd("let x = 1 ^") == "nothing");
    CHECK(withAdd("let x = add \"a^\"") == "nothing");
    CHECK(withAdd("let x = missing ^") == "nothing");
    CHECK(withAdd("# add ^") == "nothing");
}

TEST_CASE("Signature: other functions", "[ide][signature]")
{
    CHECK(helpAt("let f (g: i64 -> str) = g ^") == "g [(i64)] : str");
    CHECK(helpAt("let f () = 1\nlet x = f ^") == "f [()] : i64");
    CHECK(helpAt("type S = A of i64\nlet s = A ^") == "A [(i64)] : S");
    // The value in front of the dot is the first argument.
    CHECK(helpAt("let x = [1].append ^").starts_with("append (xs: list<'a>) [(ys: list<'a>)] : list<'a>"));
}

TEST_CASE("Signature: the effects if they are checked", "[ide][signature]")
{
    CHECK(helpAt("let f (x: i64) : unit uses console = println x\nf ^", EffectChecks::On)
          == "f [(x: i64)] : unit uses console");
}
