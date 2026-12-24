// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>
#include <string_view>
#include <vector>

#include <ide/CallHierarchy.hpp>
#include <ide/TestAnalysis.hpp>

using namespace endo::frontend;
using namespace endo::ide;
using endo::ide::testing::marked;
using endo::ide::testing::TestProject;
using endo::ide::testing::Workspace;

namespace
{

/// @return `name@line: line:column …` for each link.
[[nodiscard]] std::string shown(std::vector<CallLink> const& links)
{
    auto text = std::string {};
    for (auto const& [item, calls]: links)
    {
        text += std::format("{}@{}:", item.name.empty() ? "file" : item.name, item.place.range.line);
        for (auto const& call: calls)
            text += std::format(" {}:{}", call.line, call.column);
        text += "\n";
    }
    return text;
}

constexpr auto Source = std::string_view { "let twice x = x + x\n"
                                           "let four x =\n"
                                           "    let inner y = twice y\n"
                                           "    inner (twice x)\n"
                                           "let all = [1; 2] |> List.map twice\n"
                                           "println (four 1)\n" };

} // namespace

TEST_CASE("Calls: who calls a function", "[ide][calls]")
{
    auto project = TestProject { { { .path = "/p/t.endo", .content = std::string { Source } } } };
    auto const files = project.files();
    auto const callersAt = [&](SourcePosition position) {
        auto const item = callItemAt(*files.front().analysis, position);
        REQUIRE(item);
        return shown(callersOf(files, *item, project.modules()));
    };
    CHECK(callersAt({ .line = 1, .column = 5 }) == "file@1: 5:30\nfour@2: 4:12\ninner@3: 3:19\n");
    CHECK(callersAt({ .line = 6, .column = 10 }) == "file@1: 6:10\n");
}

TEST_CASE("Calls: what a function calls", "[ide][calls]")
{
    auto project = TestProject { { { .path = "/p/t.endo", .content = std::string { Source } } } };
    auto const files = project.files();
    auto const& analysis = *files.front().analysis;
    auto const item = callItemAt(analysis, { .line = 2, .column = 5 });
    REQUIRE(item);
    CHECK(item->definition.endLine == 4);
    CHECK(shown(calleesOf(analysis, *item)) == "twice@1: 3:19 4:12\ninner@3: 4:5\n");
}

TEST_CASE("Calls: what is no function", "[ide][calls]")
{
    auto const isItem = [](std::string_view text) {
        auto workspace = Workspace {};
        auto const [source, position] = marked(text);
        return callItemAt(workspace.analyzer().analyze("/p/t.endo", source), position).has_value();
    };
    CHECK(isItem("let ^f x = x + 1"));
    CHECK(isItem("let ^f = fun x -> x + 1"));
    CHECK(isItem("let twice f x = ^f (f x)"));
    CHECK(!isItem("let ^x = 1"));
    CHECK(!isItem("^println 1"));
    CHECK(!isItem("type ^P = { x: i64 }"));
}

TEST_CASE("Calls: from another file", "[ide][calls]")
{
    auto project =
        TestProject { { { .path = "/p/Tools.endo", .content = "let one (x: i64) : i64 = x\n" },
                        { .path = "/p/a.endo", .content = "import Tools\nopen Tools\nlet a x = one x\n" } } };
    auto const files = project.files();
    auto const item = callItemAt(*files[1].analysis, { .line = 3, .column = 11 });
    REQUIRE(item);
    CHECK(item->place.file == "/p/Tools.endo");
    CHECK(item->definition.endColumn == 27);
    CHECK(shown(callersOf(files, *item, project.modules())) == "a@3: 3:11\n");
}
