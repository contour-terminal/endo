// SPDX-License-Identifier: Apache-2.0
// No source can harm the parser, however wrong, long or deeply nested it is.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/syntax/TestParser.hpp>
#include <frontend/syntax/TestPrograms.hpp>

using namespace endo::frontend::syntax;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::IsEmpty;
using testing::isSound;
using testing::parsed;
using testing::Programs;
using testing::Random;
using testing::shown;

namespace
{

/// A text repeated.
[[nodiscard]] std::string repeated(std::string_view text, std::size_t count)
{
    auto result = std::string {};
    result.reserve(text.size() * count);
    for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, count))
        result += text;
    return result;
}

/// Checks what holds for every source: it is read without a crash, errors have places in the file,
/// no two are at the same place, and the tree is sound.
/// @return The number of errors.
std::size_t checkRobust(std::string const& source)
{
    auto const result = parsed(source);
    auto const text = print(result.file);
    auto places = std::vector<std::pair<uint32_t, uint32_t>> {};
    for (auto const& diagnostic: result.diagnostics)
        places.emplace_back(diagnostic.range.line, diagnostic.range.column);
    auto const hasPlaces =
        std::ranges::all_of(places, [](auto const& place) { return place.first > 0 && place.second > 0; });
    std::ranges::sort(places);
    if (!hasPlaces || std::ranges::adjacent_find(places) != places.end() || !isSound(result.file))
    {
        CAPTURE(source, shown(result, source), text);
        FAIL_CHECK("an error without a place, two at the same place, or a tree that is not sound");
    }
    return places.size();
}

} // namespace

TEST_CASE("Parameters behind a '...rest' leave a sound tree", "[frontend][parser]")
{
    CHECK(checkRobust("let deploy (host: str) ...argslet t log = 1") == 1);
    CHECK(checkRobust("let f ...xs (a, b) (c: i64) ...ys = 1\nlet g = fun ...xs x -> x") == 2);
}

TEST_CASE("Nesting has a limit", "[frontend][parser]")
{
    constexpr auto Many = std::size_t { 10'000 };
    auto const source = GENERATE_COPY(repeated("(", Many),
                                      "1" + repeated(" + 1", Many),
                                      "1" + repeated(" :: 1", Many),
                                      "x" + repeated("?", Many),
                                      "x" + repeated(".a", Many),
                                      "x" + repeated("[0]", Many),
                                      repeated("!", Many) + "x",
                                      repeated("- ", Many) + "x",
                                      repeated("[", Many),
                                      repeated("{ ", Many),
                                      repeated("fun x -> ", Many) + "x",
                                      repeated("ref ", Many) + "x",
                                      repeated("match x with | _ -> ", Many) + "x",
                                      repeated("lazy ", Many) + "x",
                                      repeated("& a (", Many),
                                      repeated("(& a | (", Many) + "x",
                                      repeated("& a ...(", Many),
                                      repeated("(& { A = ", Many) + "x",
                                      repeated("f ?| ", Many) + "x",
                                      repeated("let x = ", Many) + "x",
                                      repeated("let x = 1 in ", Many) + "x",
                                      repeated("while a do ", Many) + "x",
                                      repeated("if a then ", Many) + "x",
                                      "if a then b" + repeated(" elif a then b", Many) + " else c",
                                      "$\"" + repeated("{x}", Many) + "\"",
                                      "let " + repeated("(", Many),
                                      "let " + repeated("Some ", Many) + "x = 1",
                                      "match x with | " + repeated("Some ", Many) + "x -> 1",
                                      "[" + repeated("for x in y -> ", Many) + "x]");
    auto const result = parsed(source + "\nlet ok = 1");
    CAPTURE(source.substr(0, 40));
    REQUIRE(result.diagnostics.size() == 1);
    CHECK_THAT(result.diagnostics.front().message,
               ContainsSubstring("nested too deeply, split this expression"));
    auto const* const last = std::get_if<Let>(&result.file.statements.back()->node);
    REQUIRE(last != nullptr);
    CHECK(std::get<NamePattern>(last->bindings.front().target->node).name == "ok");
    CHECK(isSound(result.file));
}

TEST_CASE("Nesting below the limit is accepted", "[frontend][parser]")
{
    constexpr auto Levels = std::size_t { 250 };
    auto const source = GENERATE_COPY(repeated("(", Levels) + "x" + repeated(")", Levels),
                                      "1" + repeated(" + 1", Levels),
                                      repeated("if a then ", Levels) + "x",
                                      "if a then b" + repeated(" elif a then b", Levels) + " else c",
                                      repeated("fun x -> ", Levels) + "x");
    auto const result = parsed(source);
    CAPTURE(source);
    CHECK_THAT(shown(result, source), IsEmpty());
    CHECK(isSound(result.file));
}

TEST_CASE("What is flat has no limit", "[frontend][parser]")
{
    constexpr auto Many = std::size_t { 10'000 };
    auto const source = GENERATE_COPY("[" + repeated("1; ", Many) + "]",
                                      "let f x =\n" + repeated("    g x\n", Many),
                                      repeated("x\n", Many),
                                      "f" + repeated(" x", Many),
                                      "& a" + repeated(" b 'c' \"d\" (e) $\"{f}\"", Many),
                                      "& a" + repeated(" | b (c)", Many),
                                      "& a" + repeated(" > b", Many),
                                      "& a " + repeated("b'c'\"d\"", Many),
                                      "& a " + repeated("[*{,", Many),
                                      "$\"" + repeated("\\u{41}", Many) + "\"",
                                      "$\"" + repeated("\\\\", Many) + "\"",
                                      "{ " + repeated("a = 1; ", Many) + "}",
                                      "match x with" + repeated("\n| 1 -> 2", Many));
    CHECK_THAT(parsed(source).diagnostics, IsEmpty());
}

TEST_CASE("The sample programs have no mistakes", "[frontend][parser]")
{
    for (auto const program: Programs)
    {
        CAPTURE(program);
        CHECK_THAT(shown(parsed(program), program), IsEmpty());
    }
}

TEST_CASE("A program can end anywhere", "[frontend][parser]")
{
    for (auto const program: Programs)
        for (auto const length: std::views::iota(std::size_t { 0 }, program.size()))
            // A program that ends early has one mistake, at its end, or none.
            if (auto const source = std::string { program.substr(0, length) }; checkRobust(source) > 1)
            {
                CAPTURE(source, shown(parsed(source), source));
                FAIL_CHECK("more than one error");
            }
}

TEST_CASE("Changed programs do no harm", "[frontend][parser]")
{
    constexpr auto Rounds = 3000;
    constexpr auto MostChanges = 4;
    constexpr auto Pieces = std::to_array<std::string_view>({
        "(",
        ")",
        "[",
        "]",
        "{",
        "}",
        "\"",
        "'",
        "$\"",
        "`",
        "$(",
        "$((",
        "(*",
        "*)",
        "\n",
        "\t",
        "\\",
        "|",
        "->",
        "=",
        "let ",
        ";",
        " in ",
        "&",
        "\r",
        "#",
        "..",
        "?|",
        "-1",
        "\xFF",
        "~",
        "$x",
        "<(",
        "\0",
        ",",
        "0x",
        "@",
        "::",
        "\n)",
        " if ",
        "//",
        "<<-",
        "_",
        ">(",
        "\n| ",
        "\u202E",
        "\u201C",
        "\u200B",
        " ref ",
        "\n|> ",
        "\n  || ",
        "\nelse ",
        " match x with | _ -> ",
        "'a",
        "<",
        ">>",
        ">=",
        ": list<",
        " where ",
        " uses ",
        "\n    requires ",
        "\n        invariant ",
        "type T = ",
        "\nmodule M =\n",
        " as ",
        " of ",
        " because ",
        " assert ",
        "& ",
        "\n& a ",
        " 2>",
        "&>",
        "...",
        "*",
        "{,",
        "\n    | ",
        "&&",
        "~/",
    });
    auto random = Random { .state = 20'261'223 };
    auto const below = [&](std::size_t bound) {
        return random.next() % bound;
    };

    for ([[maybe_unused]] auto const round: std::views::iota(0, Rounds))
    {
        auto source = std::string { Programs[below(Programs.size())] };
        for ([[maybe_unused]] auto const change: std::views::iota(std::size_t { 0 }, 1 + below(MostChanges)))
        {
            auto const position = below(source.size() + 1);
            auto const piece = Pieces[below(Pieces.size())];
            auto const length = std::min(below(12), source.size() - position);
            switch (below(4))
            {
                case 0: source.insert(position, piece); break;
                case 1: source.erase(position, length); break;
                case 2: source.replace(position, length, piece); break;
                default: source.insert(position, source.substr(below(source.size() + 1), 40)); break;
            }
        }
        checkRobust(source);
    }
}

TEST_CASE("Random bytes do no harm", "[frontend][parser]")
{
    constexpr auto Rounds = 300;
    constexpr auto Length = 200;
    auto random = Random { .state = 42 };
    for ([[maybe_unused]] auto const round: std::views::iota(0, Rounds))
    {
        auto source = std::string {};
        for ([[maybe_unused]] auto const index: std::views::iota(0, Length))
            source += static_cast<char>((random.next() >> 8) & 0xFF);
        checkRobust(source);
    }
}

TEST_CASE("The time to read a file grows with its size only", "[frontend][parser]")
{
    // Each of these makes a parser slow that looks at the rest of the file for every mistake.
    constexpr auto Many = std::size_t { 20'000 };
    auto const line = GENERATE(as<std::string_view> {},
                               "\"$(\n",
                               "$\"{\n",
                               "$\"{\"\n",
                               "$\"\\u{\n",
                               "\\u{41}",
                               "\\d",
                               "'\n",
                               "f (\n",
                               "(* a\n",
                               "f )\n",
                               "x `\n",
                               "let f = (\n",
                               "let f x =\n    g (\n    g )\n",
                               "    g (\n    g )\n",
                               "let f x =\n    g )\n    (* a\n",
                               "aaaaaaaaaa ",
                               "(* a *) x ",
                               "(* a\n *) x ",
                               "f // \u202E\n",
                               "& a \"b\" 'c' (d) $\"{e}\" ",
                               "& a \"\n",
                               "& a '\n",
                               "& a (\n",
                               "& a (* b\n",
                               "& a ` $\n",
                               "(& a) ",
                               "{,",
                               "& a [{,");
    checkRobust(repeated(line, Many));
}

TEST_CASE("The time to go on in many blocks grows with the size only", "[frontend][parser]")
{
    // Each block looks for a line of its own behind the mistake in the innermost one.
    constexpr auto Levels = std::size_t { 100 };
    constexpr auto Lines = std::size_t { 2'000 };
    auto source = std::string {};
    for (auto const level: std::views::iota(std::size_t { 0 }, Levels))
        source += std::string(level + 1, ' ') + "for i in x do\n";
    source += std::string(Levels + 1, ' ') + "g )\n";
    source += repeated(std::string(Levels + 2, ' ') + "h\n", Lines);
    CHECK(checkRobust("let f x =\n" + source) == 1);
}
