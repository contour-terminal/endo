// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>
#include <string_view>
#include <vector>

#include <ide/Regions.hpp>
#include <ide/TestAnalysis.hpp>

using namespace endo::frontend;
using namespace endo::ide;
using endo::ide::testing::marked;
using endo::ide::testing::Workspace;

namespace
{

/// @return `first-last` for each fold, with `#` for a comment and `i` for imports.
[[nodiscard]] std::string foldsIn(std::string source)
{
    // In the order of FoldKind.
    constexpr auto Marks = std::string_view { " #i" };
    auto workspace = Workspace {};
    auto text = std::string {};
    for (auto const& fold: foldsOf(workspace.analyzer().analyze("/p/t.endo", std::move(source))))
        text += std::format(
            "{}-{}{};", fold.firstLine, fold.lastLine, Marks.at(static_cast<std::size_t>(fold.kind)));
    return text;
}

/// @return The texts around the `^`, the smallest first, but not the whole one.
[[nodiscard]] std::vector<std::string> selected(std::string_view text)
{
    auto workspace = Workspace {};
    auto const [source, position] = marked(text);
    auto const analysis = workspace.analyzer().analyze("/p/t.endo", source);
    auto result = std::vector<std::string> {};
    for (auto const& range: selectionsAt(analysis, position))
    {
        auto const start = analysis.lines().offsetOf(startOf(range));
        result.push_back(source.substr(start, analysis.lines().offsetOf(endOf(range)) - start));
    }
    REQUIRE(result.back() == source);
    result.pop_back();
    return result;
}

} // namespace

TEST_CASE("Folds: definitions, branches and types", "[ide][regions]")
{
    CHECK(foldsIn("let f x =\n    match x with\n    | 1 -> 2\n    | _ -> 3\nlet a = 1\n") == "1-4 ;2-4 ;");
    CHECK(foldsIn("type S =\n    | A\n    | B\n") == "1-3 ;");
    CHECK(foldsIn("module M =\n    let a = 1\n    let b = 2\n") == "1-3 ;");
    CHECK(foldsIn("let a = 1\nlet b = 2\n").empty());
}

TEST_CASE("Folds: comments and imports", "[ide][regions]")
{
    CHECK(foldsIn("# a\n# b\n# c\nlet x = 1 # d\n# e\n") == "1-3#;");
    CHECK(foldsIn("(* a\n   b *)\nlet x = 1\n") == "1-2#;");
    CHECK(foldsIn("import A\nimport B\nopen A\n\nimport C\n") == "1-3i;");
}

TEST_CASE("Selections: from the name to the statement", "[ide][regions]")
{
    CHECK(selected("let a = 1\nlet f x = x + twice (^a * 2)")
          == std::vector<std::string> {
              "a", "a * 2", "(a * 2)", "twice (a * 2)", "x + twice (a * 2)", "let f x = x + twice (a * 2)" });
    CHECK(selected("let a = 1\n^\nlet b = 2").empty());
}
