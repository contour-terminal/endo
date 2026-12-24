// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>
#include <string_view>
#include <vector>

#include <ide/Definition.hpp>
#include <ide/TestAnalysis.hpp>

using namespace endo::frontend;
using namespace endo::ide;
using core::platform::testing::FileEntry;
using endo::ide::testing::marked;
using endo::ide::testing::Workspace;

namespace
{

/// @return `file line:column` of the type of what stands at the `^`.
[[nodiscard]] std::string typeOf(std::string_view text, std::vector<FileEntry> const& files = {})
{
    auto workspace = Workspace { files };
    auto const [source, position] = marked(text);
    auto const place = typeDefinitionAt(workspace.analyzer().analyze("/p/t.endo", source), position);
    return place
               ? std::format("{} {}:{}", place->file.generic_string(), place->range.line, place->range.column)
               : "nothing";
}

} // namespace

TEST_CASE("Type definition: the type of a value", "[ide][definition]")
{
    CHECK(typeOf("type P = { x: i64 }\nlet p = { x = 1 }\nlet y = ^p.x") == "/p/t.endo 1:6");
    CHECK(typeOf("type P = { x: i64 }\nlet ^f (n: i64) : P = { x = n }") == "/p/t.endo 1:6");
    CHECK(typeOf("type P = { x: i64 }\nlet ^all = Some [{ x = 1 }]") == "/p/t.endo 1:6");
    CHECK(typeOf("type P = { x: i64 }\nlet f (p: ^P) = p.x") == "/p/t.endo 1:6");
    CHECK(typeOf("type Q = { n: i64 }\ntype P = { q: Q }\nlet f (p: P) = p.^q") == "/p/t.endo 1:6");
    CHECK(typeOf("module M =\n    type P = { x: i64 }\nlet f (p: M.P) = ^p") == "/p/t.endo 2:10");
}

TEST_CASE("Type definition: what has none", "[ide][definition]")
{
    CHECK(typeOf("let ^x = 1") == "nothing");
    CHECK(typeOf("let x = 1\n^") == "nothing");
    CHECK(typeOf("let ^x = nothingKnown") == "nothing");
}

TEST_CASE("Type definition: in another file", "[ide][definition]")
{
    auto const files =
        std::vector<FileEntry> { { .path = "/p/Shapes.endo",
                                   .content = "type P = { x: i64 }\nlet origin : P = { x = 0 }\n" } };
    CHECK(typeOf("import Shapes\nlet ^o = Shapes.origin", files) == "/p/Shapes.endo 1:6");
}

TEST_CASE("Module links: the files behind import and open", "[ide][definition]")
{
    auto workspace = Workspace { { { .path = "/p/Tools.endo", .content = "let one : i64 = 1\n" } } };
    auto const analysis =
        workspace.analyzer().analyze("/p/t.endo", "import Tools\nopen Tools\nimport Nowhere\nopen Option");
    auto text = std::string {};
    for (auto const& link: moduleLinksOf(analysis))
        text += std::format("{}:{}-{} {}\n",
                            link.range.line,
                            link.range.column,
                            link.range.endColumn,
                            link.file.generic_string());
    CHECK(text == "1:8-13 /p/Tools.endo\n2:6-11 /p/Tools.endo\n");
}
