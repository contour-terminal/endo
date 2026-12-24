// SPDX-License-Identifier: Apache-2.0
#include <lsp/TestSession.hpp>

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace endo::lsp::testing;

namespace
{

/// @return A request about a document.
[[nodiscard]] Json about(std::string const& method, Json params = Json::object(), int id = 2)
{
    params["textDocument"] = Json { { "uri", Uri } };
    return sendRequest("textDocument/" + method, params, id);
}

/// @return A range that starts and ends in front of a line.
[[nodiscard]] Json linesFrom(int first, int behind)
{
    return Json { { "start", Json { { "line", first }, { "character", 0 } } },
                  { "end", Json { { "line", behind }, { "character", 0 } } } };
}

[[nodiscard]] Json resultFor(std::string_view source, Json const& request)
{
    return run({ opened(source), request }).resultOf(2);
}

/// @return The edits as `line:character-line:character text`.
[[nodiscard]] std::vector<std::string> shown(Json const& edits)
{
    auto result = std::vector<std::string> {};
    for (auto const& edit: edits)
    {
        auto const& [start, end] = std::pair { edit["range"]["start"], edit["range"]["end"] };
        result.push_back(std::format("{}:{}-{}:{} {}",
                                     start["line"].get<int>(),
                                     start["character"].get<int>(),
                                     end["line"].get<int>(),
                                     end["character"].get<int>(),
                                     edit["newText"].get<std::string>()));
    }
    return result;
}

} // namespace

TEST_CASE("Server: the outline of a document", "[lsp][symbols]")
{
    auto const symbols = resultFor("type P = { x: i64 }\nlet f (p: P) = p.x\n", about("documentSymbol"));
    REQUIRE(symbols.size() == 2);
    CHECK(symbols[0]["name"] == "P");
    CHECK(symbols[0]["kind"] == 23);
    CHECK(symbols[0]["children"][0]["name"] == "x");
    CHECK(symbols[0]["children"][0]["detail"] == "i64");
    CHECK(symbols[1]["kind"] == 12);
    CHECK(symbols[1]["detail"] == "P -> i64");
    CHECK(symbols[1]["selectionRange"]["start"]["character"] == 4);
    CHECK(run({ about("documentSymbol") }).resultOf(2) == Json::array());
}

TEST_CASE("Server: folding", "[lsp][folding]")
{
    CHECK(resultFor("# a\n# b\nlet f x =\n    x\n", about("foldingRange"))
          == Json::array({ Json { { "startLine", 0 }, { "endLine", 1 }, { "kind", "comment" } },
                           Json { { "startLine", 2 }, { "endLine", 3 }, { "kind", "region" } } }));
}

TEST_CASE("Server: selection ranges, one for each place", "[lsp][selection]")
{
    auto const places = Json { { "positions",
                                 Json::array({ Json { { "line", 0 }, { "character", 8 } },
                                               Json { { "line", 1 }, { "character", 0 } } }) } };
    auto const ranges = resultFor("let a = 12\n", about("selectionRange", places));
    REQUIRE(ranges.size() == 2);
    CHECK(ranges[0]["range"]["start"]["character"] == 8);
    CHECK(ranges[0]["parent"]["range"]["start"]["character"] == 0);
    CHECK(ranges[0]["parent"]["parent"]["range"]["end"]["line"] == 1);
    CHECK(!ranges[1].contains("parent"));
}

TEST_CASE("Server: tokens, and what is new in them", "[lsp][tokens]")
{
    auto const session = run({ opened("let a = 1\nlet b = a\n"),
                               about("semanticTokens/full", Json::object(), 2),
                               about("semanticTokens/range", Json { { "range", linesFrom(1, 2) } }, 3),
                               changed("let a = 1\nlet x = 2\nlet b = a\n"),
                               about("semanticTokens/full/delta", Json { { "previousResultId", "1" } }, 4),
                               about("semanticTokens/full/delta", Json { { "previousResultId", "2" } }, 5),
                               about("semanticTokens/full/delta", Json { { "previousResultId", "?" } }, 6) });
    auto const first = session.resultOf(2)["data"].get<std::vector<int>>();
    CHECK(first == std::vector { 0, 0, 3, 0, 0, 0, 4, 1, 5, 1, 0, 2, 1, 1, 0, 0, 2, 1, 4, 0,
                                 1, 0, 3, 0, 0, 0, 4, 1, 5, 1, 0, 2, 1, 1, 0, 0, 2, 1, 5, 0 });
    CHECK(session.resultOf(3)["data"].size() == 20);
    CHECK(session.resultOf(3)["data"][0] == 1);

    // An editor makes the new numbers from the old ones.
    auto const whole = session.resultOf(6)["data"].get<std::vector<int>>();
    CHECK(whole.size() == 60);
    auto data = first;
    auto const edits = session.resultOf(4)["edits"];
    REQUIRE(edits.size() == 1);
    auto const start = data.begin() + edits[0]["start"].get<int>();
    auto const at = data.erase(start, start + edits[0]["deleteCount"].get<int>());
    auto const added = edits[0]["data"].get<std::vector<int>>();
    data.insert(at, added.begin(), added.end());
    CHECK(data == whole);
    CHECK(session.resultOf(5)["edits"].empty());
}

TEST_CASE("Server: inlay hints", "[lsp][hints]")
{
    auto const hints =
        resultFor("let a = 1\nlet b = \"x\"\n", about("inlayHint", Json { { "range", linesFrom(1, 2) } }));
    REQUIRE(hints.size() == 1);
    CHECK(hints[0]["label"] == ": str");
    CHECK(hints[0]["position"] == Json { { "line", 1 }, { "character", 5 } });
}

TEST_CASE("Server: signature help", "[lsp][signature]")
{
    constexpr auto Source = std::string_view { "let add (a: i64) (b: i64) : i64 = a + b\nlet c = add 1 \n" };
    auto const help = run({ opened(Source), asked("signatureHelp", 1, 14) }).resultOf(2);
    CHECK(help["signatures"][0]["label"] == "add (a: i64) (b: i64) : i64");
    CHECK(help["signatures"][0]["parameters"][1]["label"] == "(b: i64)");
    CHECK(help["activeParameter"] == 1);
    CHECK(run({ opened(Source), asked("signatureHelp", 1, 7) }).resultOf(2).is_null());

    auto const abilities = Json::parse(R"({"capabilities":{"textDocument":{"signatureHelp":
        {"signatureInformation":{"parameterInformation":{"labelOffsetSupport":true}}}}}})");
    auto const withOffsets = run({ opened(Source), asked("signatureHelp", 1, 14) },
                                 {},
                                 endo::frontend::EffectChecks::Off,
                                 abilities)
                                 .resultOf(2);
    CHECK(withOffsets["signatures"][0]["parameters"][1]["label"] == Json::array({ 13, 21 }));
}

TEST_CASE("Server: formatting of some lines", "[lsp][formatting]")
{
    auto const format = [](std::string_view source, int first, int behind) {
        return shown(
            resultFor(source, about("rangeFormatting", Json { { "range", linesFrom(first, behind) } })));
    };
    CHECK(format("let a  = 1\nlet b  = 2\n", 0, 1) == std::vector<std::string> { "0:0-0:10 let a = 1" });
    CHECK(format("let a  = 1\nlet b = 2\n", 1, 2).empty());
    CHECK(format("let a  = 1\nlet =\n", 0, 1).empty());
}

TEST_CASE("Server: formatting while typing", "[lsp][formatting]")
{
    auto const type = [](std::string_view source, int line, int character, std::string_view typed) {
        return shown(
            resultFor(source,
                      about("onTypeFormatting",
                            Json { { "position", Json { { "line", line }, { "character", character } } },
                                   { "ch", typed } })));
    };
    CHECK(type("let f x =\n\n", 1, 0, "\n") == std::vector<std::string> { "1:0-1:0     " });
    CHECK(type("match 1 with\n  |", 1, 3, "|") == std::vector<std::string> { "1:0-1:2 " });
    CHECK(type("let a = 1", 0, 9, "1").empty());
}
