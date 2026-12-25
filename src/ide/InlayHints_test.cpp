// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>
#include <string_view>
#include <vector>

#include <ide/InlayHints.hpp>
#include <ide/TestAnalysis.hpp>

using namespace endo::frontend;
using namespace endo::ide;
using endo::ide::testing::Workspace;

namespace
{

constexpr auto WholeFile = SourceRange { .line = 1, .column = 1, .endLine = 999, .endColumn = 1 };

/// @return The source with the hints in it.
[[nodiscard]] std::string hinted(std::string const& source, SourceRange const& range = WholeFile)
{
    auto workspace = Workspace {};
    auto const analysis = workspace.analyzer().analyze("/p/t.endo", source);
    auto text = std::string {};
    auto done = std::size_t { 0 };
    for (auto const& hint: typeHintsIn(analysis, range))
    {
        auto const at = analysis.lines().offsetOf(hint.position);
        text += source.substr(done, at - done) + "<" + hint.type + ">";
        done = at;
    }
    return text + source.substr(done);
}

} // namespace

TEST_CASE("Type hints: what is not written", "[ide][hints]")
{
    CHECK(hinted("let x = 1") == "let x<i64> = 1");
    CHECK(hinted("let add a (b: i64) = a + b") == "let add a<i64> (b: i64)<i64> = a + b");
    CHECK(hinted("let id x = x") == "let id x<'a><'a> = x");
    CHECK(hinted("let (a, b) = (1, true)") == "let (a<i64>, b<bool>) = (1, true)");
    CHECK(hinted("for n in [1] do println n") == "for n<i64> in [1] do println n");
    CHECK(hinted("let xs : list<i64> = [for n in [1] -> n]")
          == "let xs : list<i64> = [for n<i64> in [1] -> n]");
    CHECK(hinted("let f : i64 -> i64 = fun n -> n") == "let f : i64 -> i64 = fun n<i64> -> n");
}

TEST_CASE("Type hints: nothing where a type is written or not known", "[ide][hints]")
{
    CHECK(hinted("let x : i64 = 1") == "let x : i64 = 1");
    CHECK(hinted("let f (x: i64) : i64 = x") == "let f (x: i64) : i64 = x");
    CHECK(hinted("let f () : i64 = 1") == "let f () : i64 = 1");
    CHECK(hinted("let x = missing") == "let x = missing");
    // Its condition is a function that nobody has written.
    CHECK(hinted("let f (xs: list<(i64 where self > 0)>) : unit = ()")
          == "let f (xs: list<(i64 where self > 0)>) : unit = ()");
}

TEST_CASE("Type hints: only in the range", "[ide][hints]")
{
    CHECK(hinted("let a = 1\nlet b = 2\nlet c = 3", { .line = 2, .column = 1, .endLine = 2, .endColumn = 10 })
          == "let a = 1\nlet b<i64> = 2\nlet c = 3");
}
