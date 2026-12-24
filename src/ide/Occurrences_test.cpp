// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <ide/Occurrences.hpp>
#include <ide/TestAnalysis.hpp>

using namespace endo::frontend;
using namespace endo::ide;
using endo::ide::testing::marked;
using endo::ide::testing::TestProject;
using endo::ide::testing::Workspace;

namespace
{

[[nodiscard]] std::string shown(std::vector<Occurrence> const& occurrences)
{
    // In the order of OccurrenceKind.
    constexpr auto Marks = std::string_view { "rwd" };
    auto text = std::string {};
    for (auto const& each: occurrences)
        text += std::format("{}{}{}:{}",
                            text.empty() ? "" : " ",
                            Marks.at(static_cast<std::size_t>(each.kind)),
                            each.range.line,
                            each.range.column);
    return text;
}

/// @return The places of what stands at the `^`: `d` for a definition, `w` for an assignment, `r` for others.
[[nodiscard]] std::string placesOf(std::string_view text)
{
    auto workspace = Workspace {};
    auto const [source, position] = marked(text);
    return shown(occurrencesAt(workspace.analyzer().analyze("/p/t.endo", source), position));
}

} // namespace

TEST_CASE("Occurrences: a value and its uses", "[ide][occurrences]")
{
    CHECK(placesOf("let ^twice x = x + x\nlet y = twice (twice 2)") == "d1:5 r2:9 r2:16");
    CHECK(placesOf("let twice x = ^x + x\nlet x = twice 2") == "d1:11 r1:15 r1:19");
    CHECK(placesOf("let a = 1\nlet a = ^a + 1\nlet b = a") == "d1:5 r2:9");
    CHECK(placesOf("let a = 1 ^").empty());
}

TEST_CASE("Occurrences: an assignment is a write", "[ide][occurrences]")
{
    CHECK(placesOf("let mut ^n = 1\nn <- n + 1") == "d1:9 w2:1 r2:6");
}

TEST_CASE("Occurrences: types, cases and fields", "[ide][occurrences]")
{
    CHECK(placesOf("type P = { ^x: i64 }\nlet p = { x = 1 }\nlet y = p.x") == "d1:12 r2:11 r3:11");
    CHECK(placesOf("type S = A | ^B\nlet s = B\nlet n = match s with | A -> 1 | B -> 2")
          == "d1:14 r2:9 r3:33");
    CHECK(placesOf("type ^P = { x: i64 }\nlet f (p: P) = p.x") == "d1:6 r2:11");
}

TEST_CASE("Occurrences: several files", "[ide][occurrences]")
{
    auto project =
        TestProject { { { .path = "/p/Tools.endo", .content = "let twice (x: i64) : i64 = x + x\n" },
                        { .path = "/p/a.endo", .content = "import Tools\nlet a = Tools.twice 2\n" },
                        { .path = "/p/b.endo", .content = "let twice x = x\nlet b = twice 2\n" } } };
    auto const files = project.files();
    auto const placesFrom = [&](std::size_t file, SourcePosition position) {
        auto const* const name = files[file].analysis->nameAt(position);
        REQUIRE(name != nullptr);
        auto text = std::string {};
        for (auto const& each: occurrencesIn(files, SymbolKey { *name->symbol, project.modules() }))
            text += std::format("{}: {}\n", files[each.file].path.generic_string(), shown(each.occurrences));
        return text;
    };
    constexpr auto Both = std::string_view { "/p/Tools.endo: d1:5\n/p/a.endo: r2:15\n" };
    CHECK(placesFrom(0, { .line = 1, .column = 5 }) == Both);
    CHECK(placesFrom(1, { .line = 2, .column = 15 }) == Both);
    CHECK(placesFrom(2, { .line = 1, .column = 5 }) == "/p/b.endo: d1:5 r2:9\n");
}

TEST_CASE("Occurrences: what others can see", "[ide][occurrences]")
{
    auto const isSeen = [](std::string_view text, std::string const& path) {
        auto workspace = Workspace {};
        auto const [source, position] = marked(text);
        auto const analysis = workspace.analyzer().analyze(path, source);
        return isSeenByOthers(*analysis.nameAt(position)->symbol, analysis.path());
    };
    CHECK(isSeen("let ^f (x: i64) : i64 = x", "/p/Tools.endo"));
    CHECK(!isSeen("let f (^x: i64) : i64 = x", "/p/Tools.endo"));
    CHECK(!isSeen("let ^f x = x + 1", "/p/t.endo"));
    CHECK(isSeen("^println 1", "/p/t.endo"));
}
