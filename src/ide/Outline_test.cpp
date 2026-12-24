// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include <ide/Outline.hpp>
#include <ide/TestAnalysis.hpp>

using namespace endo::frontend;
using namespace endo::ide;
using endo::ide::testing::Workspace;

namespace
{

[[nodiscard]] std::string shown(std::vector<OutlineEntry> const& entries, std::string const& indent = {})
{
    // In the order of OutlineKind.
    constexpr auto Kinds = std::to_array<std::string_view>(
        { "module", "value", "function", "property", "record", "union", "alias", "field", "case" });
    auto text = std::string {};
    for (auto const& each: entries)
        text += std::format("{}{} {}{}{}\n{}",
                            indent,
                            Kinds.at(static_cast<std::size_t>(each.kind)),
                            each.name,
                            each.type.empty() ? "" : ": ",
                            each.type,
                            shown(each.children, indent + "  "));
    return text;
}

[[nodiscard]] std::vector<OutlineEntry> outlined(std::string source)
{
    auto workspace = Workspace {};
    return outlineOf(workspace.analyzer().analyze("/p/t.endo", std::move(source)));
}

} // namespace

TEST_CASE("Outline: definitions with their parts", "[ide][outline]")
{
    CHECK(shown(outlined("let one = 1\n"
                         "let twice x =\n"
                         "    let inner y = y + 1\n"
                         "    let n = inner x\n"
                         "    n + x\n"
                         "type P = { x: i64; y: str }\n"
                         "type S = A | B of i64\n"
                         "type Port = i64 where self > 0\n"
                         "module M =\n"
                         "    let two = 2\n"
                         "println one\n"))
          == "value one: i64\n"
             "function twice: i64 -> i64\n"
             "  function inner: i64 -> i64\n"
             "record P\n"
             "  field x: i64\n"
             "  field y: str\n"
             "union S\n"
             "  case A: S\n"
             "  case B: i64 -> S\n"
             "alias Port\n"
             "module M\n"
             "  value two: i64\n");
}

TEST_CASE("Outline: a property, several names and a mistake", "[ide][outline]")
{
    CHECK(shown(outlined("let mut n = 1\n"
                         "let size with get () = n and set (v) = n <- v\n"
                         "let (a, b) = (1, 2)\n"
                         "let = 1\n"
                         "let c = 3\n"))
          == "value n: i64\nproperty size: i64\nvalue a: i64\nvalue b: i64\nvalue c: i64\n");
}

TEST_CASE("Outline: places", "[ide][outline]")
{
    auto const entries = outlined("let f x =\n    x + 1\n");
    REQUIRE(entries.size() == 1);
    CHECK(entries.front().range == SourceRange { .line = 1, .column = 1, .endLine = 2, .endColumn = 10 });
    CHECK(entries.front().nameRange == SourceRange { .line = 1, .column = 5, .endLine = 1, .endColumn = 6 });
}

TEST_CASE("Outline: how a name is found", "[ide][outline]")
{
    CHECK(isFoundBy("readLines", ""));
    CHECK(isFoundBy("readLines", "lines"));
    CHECK(isFoundBy("readLines", "RL"));
    CHECK(!isFoundBy("readLines", "lr"));
    CHECK(!isFoundBy("read", "reads"));
}
