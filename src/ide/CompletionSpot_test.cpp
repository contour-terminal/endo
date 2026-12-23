// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <ide/CompletionSpot.hpp>
#include <ide/TestAnalysis.hpp>

using namespace endo::frontend;
using namespace endo::ide;
using endo::ide::testing::marked;
using endo::ide::testing::Workspace;

namespace
{

[[nodiscard]] CompletionSpot spotAt(std::string_view text)
{
    auto workspace = Workspace {};
    auto const [source, position] = marked(text);
    return completionSpotAt(
               SourceLines { source },
               position,
               [&](std::string withName) {
                   return std::optional { workspace.analyzer().analyze("/p/t.endo", std::move(withName)) };
               })
        .spot;
}

[[nodiscard]] CompletionPlace placeAt(std::string_view text)
{
    return spotAt(text).place;
}

/// @return For a place in a command: the program, the arguments in front, what is written, and its columns.
[[nodiscard]] std::string commandAt(std::string_view text)
{
    auto const spot = spotAt(text);
    auto result = spot.command;
    for (auto const& argument: spot.arguments)
        result += std::format(" [{}]", argument);
    if (spot.place != CompletionPlace::Argument)
        result += spot.place == CompletionPlace::Path ? " file" : " other";
    return std::format("{} '{}' {}-{}", result, spot.written, spot.replaced.column, spot.replaced.endColumn);
}

} // namespace

TEST_CASE("CompletionSpot: what fits at a place", "[ide][spot]")
{
    using enum CompletionPlace;
    CHECK(placeAt("& ec^") == Program);
    CHECK(placeAt("& git ^") == Argument);
    CHECK(placeAt("& git > ^") == Path);
    CHECK(placeAt("let x = ^") == Value);
    CHECK(placeAt("^") == Value);
    CHECK(placeAt("& echo (^)") == Value);
    CHECK(placeAt("1 |> ^") == Function);
    CHECK(placeAt("let s = \"a\"\ns.^") == Member);
    CHECK(placeAt("open Tools with (^") == Member);
    CHECK(placeAt("type P = { a: i64 }\nlet f (p: P) = { p with ^ }") == Field);
    CHECK(placeAt("let f x =\n    match x with\n    | ^ -> 1") == Case);
    CHECK(placeAt("let y: ^") == Type);
    CHECK(placeAt("import T^") == Import);
    CHECK(placeAt("open T^") == Open);
    CHECK(placeAt("# a ^") == None);
    CHECK(placeAt("let s = \"a ^\"") == None);
    CHECK(placeAt("let na^") == None);
    CHECK(placeAt("let x = 12^") == None);
}

TEST_CASE("CompletionSpot: the word that is replaced", "[ide][spot]")
{
    auto const spot = spotAt("let abc = 1\nab^c");
    CHECK(spot.replaced == SourceRange { .line = 2, .column = 1, .endLine = 2, .endColumn = 4 });
    CHECK(spot.written == "ab");
    CHECK(spot.prefix == "ab");
}

TEST_CASE("CompletionSpot: what is in front of a dot", "[ide][spot]")
{
    CHECK(spotAt("Tools.Text.^").base == "Tools.Text");
    CHECK(spotAt("import Tools.^").base == "Tools");
    CHECK(spotAt("let y: Tools.^").base == "Tools");
    CHECK(spotAt("open Tools with (^").base == "Tools");

    auto const value = spotAt("(1 + 2).^");
    CHECK(value.base.empty());
    REQUIRE(value.type);
    CHECK(toString(*value.type) == "i64");

    auto const piped = spotAt("\"a\" |> ^");
    REQUIRE(piped.type);
    CHECK(toString(*piped.type) == "str");
}

TEST_CASE("CompletionSpot: the argument of a command", "[ide][spot]")
{
    CHECK(commandAt("& git log ^") == "git [log] '' 11-11");
    CHECK(commandAt("& git log ^ --all") == "git [log] '' 11-11");
    CHECK(commandAt("& ls | grep a^") == "grep 'a' 13-14");
    CHECK(commandAt("& cat src/ma^") == "cat 'src/ma' 7-13");
    CHECK(commandAt("& cat src/ma^in.cpp next") == "cat 'src/ma' 7-19");
    CHECK(commandAt("& cat 2024^") == "cat '2024' 7-11");
    CHECK(commandAt("& tar xf 1.^") == "tar [xf] '1.' 10-12");
    CHECK(commandAt("& cat \"my fi^\"") == "cat '\"my fi' 7-14");
    CHECK(commandAt("& cat ~/a^") == "cat '~/a' 7-10");
    CHECK(commandAt("& ls --al^") == "ls '--al' 6-10");
    CHECK(commandAt("& sort < in^") == "sort file 'in' 10-12");
    CHECK(commandAt("& sort a > ou^t b") == "sort file 'ou' 12-15");
    CHECK(commandAt("& f \"a b\" 'c d' (1 + 2) ^") == "f [a b] [c d] [(1 + 2)] '' 25-25");
}

TEST_CASE("CompletionSpot: quotes of a word", "[ide][spot]")
{
    auto const check = [](std::string_view text, std::string_view prefix, WordQuotes quotes) {
        CAPTURE(text);
        auto const spot = spotAt(text);
        CHECK(spot.prefix == prefix);
        CHECK(spot.quotes == quotes);
    };
    check("& cat my^", "my", WordQuotes::None);
    check("& cat \"my fi^\"", "my fi", WordQuotes::Double);
    check("& cat 'my fi^'", "my fi", WordQuotes::Single);
    check("& cat $\"my fi^\"", "my fi", WordQuotes::Interpolated);
    check("& cat ~/a^", "~/a", WordQuotes::None);
    check("& cat a'b c'd^", "ab cd", WordQuotes::None);
}

TEST_CASE("CompletionSpot: a quote that is still open", "[ide][spot]")
{
    CHECK(commandAt("& cat \"my fi^") == "cat '\"my fi' 7-13");
    CHECK(commandAt("& cat 'my fi^") == "cat ''my fi' 7-13");
    CHECK(commandAt("& cat a \"^") == "cat [a] '\"' 9-10");
    CHECK(commandAt("& cat \"my fi^\nlet x = 1") == "cat '\"my fi' 7-13");
    CHECK(spotAt("& cat \"my fi^").prefix == "my fi");
    CHECK(spotAt("& cat \"my fi^").quotes == WordQuotes::Double);
    CHECK(spotAt("& cat 'my fi^").quotes == WordQuotes::Single);
    CHECK(placeAt("let s = \"a ^") == CompletionPlace::None);
    // This quote starts no string.
    CHECK(placeAt("let f (x: 'a) = ^") == CompletionPlace::Value);
}
