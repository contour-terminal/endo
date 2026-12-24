// SPDX-License-Identifier: Apache-2.0
#include <lsp/TestSession.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <format>
#include <string>
#include <string_view>
#include <vector>

using namespace endo::lsp::testing;
using Catch::Matchers::ContainsSubstring;
using core::platform::testing::FileEntry;
using endo::frontend::EffectChecks;

namespace
{

/// What an editor says that has the folder `/p` open.
[[nodiscard]] Json withFolder()
{
    return Json::parse(R"({"workspaceFolders":[{"uri":"file:///p","name":"p"}]})");
}

/// A module and a file that uses it; only the module's text says where it is.
constexpr auto Tools = std::string_view { "let twice (x: i64) : i64 = x + x\n" };
constexpr auto User = std::string_view { "import Tools\nlet a = Tools.twice 2\n" };

[[nodiscard]] std::vector<FileEntry> files()
{
    return { { .path = "/p/Tools.endo", .content = std::string { Tools } },
             { .path = "/p/sub/other.endo", .content = "let twice = 1\n" },
             { .path = "/p/.git/x.endo", .content = "import Tools\nlet a = Tools.twice 2\n" },
             { .path = "/p/user.endo", .content = std::string { User } } };
}

[[nodiscard]] Json renaming(int line, int character, std::string_view name)
{
    auto request = asked("rename", line, character);
    request["params"]["newName"] = name;
    return request;
}

/// @return `uri line:character` for each location.
[[nodiscard]] std::vector<std::string> shown(Json const& locations)
{
    auto result = std::vector<std::string> {};
    for (auto const& each: locations)
        result.push_back(std::format("{} {}:{}",
                                     each["uri"].get<std::string>(),
                                     each["range"]["start"]["line"].get<int>(),
                                     each["range"]["start"]["character"].get<int>()));
    return result;
}

/// The same request, but for another document.
[[nodiscard]] Json in(std::string_view uri, Json request)
{
    request["params"]["textDocument"]["uri"] = uri;
    return request;
}

} // namespace

TEST_CASE("Server: references in all files of the folder", "[lsp][references]")
{
    constexpr auto ToolsUri = std::string_view { "file:///p/Tools.endo" };
    auto const session = run({ opened(Tools, ToolsUri), in(ToolsUri, asked("references", 0, 4)) },
                             files(),
                             EffectChecks::Off,
                             withFolder());
    CHECK(shown(session.resultOf(2))
          == std::vector<std::string> { "file:///p/Tools.endo 0:4", "file:///p/user.endo 1:14" });

    auto withoutDefinition = in(ToolsUri, asked("references", 0, 4));
    withoutDefinition["params"]["context"] = Json { { "includeDeclaration", false } };
    CHECK(shown(run({ opened(Tools, ToolsUri), withoutDefinition }, files(), EffectChecks::Off, withFolder())
                    .resultOf(2))
          == std::vector<std::string> { "file:///p/user.endo 1:14" });
}

TEST_CASE("Server: an open file counts as it is in the editor", "[lsp][references]")
{
    constexpr auto UserUri = std::string_view { "file:///p/user.endo" };
    auto const session = run({ opened("import Tools\nlet b = 1\nlet a = Tools.twice 2\n", UserUri),
                               in(UserUri, asked("references", 2, 15)) },
                             files(),
                             EffectChecks::Off,
                             withFolder());
    CHECK(shown(session.resultOf(2))
          == std::vector<std::string> { "file:///p/user.endo 2:14", "file:///p/Tools.endo 0:4" });
}

TEST_CASE("Server: highlights tell reading from writing", "[lsp][highlight]")
{
    auto const highlights =
        run({ opened("let mut n = 1\nn <- n + 1\n"), asked("documentHighlight", 0, 8) }).resultOf(2);
    REQUIRE(highlights.size() == 3);
    CHECK(highlights[0]["kind"] == 3);
    CHECK(highlights[1]["kind"] == 3);
    CHECK(highlights[2]["kind"] == 2);
}

TEST_CASE("Server: rename in several files", "[lsp][rename]")
{
    constexpr auto UserUri = std::string_view { "file:///p/user.endo" };
    auto const session = run({ opened(User, UserUri), in(UserUri, renaming(1, 14, "dup")) },
                             files(),
                             EffectChecks::Off,
                             withFolder());
    auto const changes = session.resultOf(2)["changes"];
    REQUIRE(changes.size() == 2);
    CHECK(changes["file:///p/Tools.endo"][0]["newText"] == "dup");
    CHECK(changes["file:///p/Tools.endo"][0]["range"]["start"]["character"] == 4);
    CHECK(changes["file:///p/user.endo"][0]["range"]["end"]["character"] == 19);
}

TEST_CASE("Server: a rename says for which versions it is", "[lsp][rename]")
{
    auto abilities = withFolder();
    abilities["capabilities"]["workspace"]["workspaceEdit"]["documentChanges"] = true;
    constexpr auto UserUri = std::string_view { "file:///p/user.endo" };
    auto const changes = run({ opened(User, UserUri), in(UserUri, renaming(1, 14, "dup")) },
                             files(),
                             EffectChecks::Off,
                             abilities)
                             .resultOf(2)["documentChanges"];
    REQUIRE(changes.size() == 2);
    CHECK(changes[0]["textDocument"] == Json { { "uri", "file:///p/Tools.endo" }, { "version", nullptr } });
    CHECK(changes[1]["textDocument"] == Json { { "uri", "file:///p/user.endo" }, { "version", 1 } });
}

TEST_CASE("Server: a rename that cannot be done says why", "[lsp][rename]")
{
    CHECK(run({ opened("println 1"), renaming(0, 0, "x") }).errorOf(2) == "`println` is built in");
    CHECK(run({ opened("println 1"), asked("prepareRename", 0, 0) }).errorOf(2) == "`println` is built in");
    CHECK_THAT(run({ opened("let a = 1\nlet f b = a + b"), renaming(0, 4, "b") }).errorOf(2),
               ContainsSubstring("would mean something else"));
    // Nobody knows who uses it.
    constexpr auto ToolsUri = std::string_view { "file:///p/Tools.endo" };
    CHECK_THAT(run({ opened(Tools, ToolsUri), in(ToolsUri, renaming(0, 4, "dup")) }, files()).errorOf(2),
               ContainsSubstring("open the folder"));
    // Its parameter is a matter of this file alone.
    CHECK(run({ opened(Tools, ToolsUri), in(ToolsUri, renaming(0, 11, "n")) }, files())
              .resultOf(2)["changes"]["file:///p/Tools.endo"]
              .size()
          == 3);
}

TEST_CASE("Server: what is renamed", "[lsp][rename]")
{
    auto const target = run({ opened("let abc = 1"), asked("prepareRename", 0, 5) }).resultOf(2);
    CHECK(target["placeholder"] == "abc");
    CHECK(target["range"]["end"]["character"] == 7);
}

TEST_CASE("Server: symbols of the folder", "[lsp][symbols]")
{
    auto const symbolsFor = [](std::string_view query) {
        auto text = std::string {};
        for (auto const& each: run({ opened("module M =\n    let twig = 1\n"),
                                     sendRequest("workspace/symbol", Json { { "query", query } }, 2) },
                                   files(),
                                   EffectChecks::Off,
                                   withFolder())
                                   .resultOf(2))
            text += std::format("{} {} {}\n",
                                each["name"].get<std::string>(),
                                each.value("containerName", "-"),
                                each["location"]["uri"].get<std::string>());
        return text;
    };
    CHECK(symbolsFor("TW")
          == "twig M file:///p/t.endo\ntwice - file:///p/Tools.endo\ntwice - file:///p/sub/other.endo\n");
    CHECK(symbolsFor("nothing").empty());
}

TEST_CASE("Server: type definition", "[lsp][definition]")
{
    auto const place =
        run({ opened("type P = { x: i64 }\nlet p = { x = 1 }\n"), asked("typeDefinition", 1, 4) })
            .resultOf(2);
    CHECK(place["range"]["start"] == Json { { "line", 0 }, { "character", 5 } });
}

TEST_CASE("Server: calls", "[lsp][calls]")
{
    constexpr auto UserUri = std::string_view { "file:///p/user.endo" };
    auto const ask = [&](std::vector<Json> const& messages) {
        return run(messages, files(), EffectChecks::Off, withFolder()).resultOf(2);
    };
    auto const items = ask({ opened(User, UserUri), in(UserUri, asked("prepareCallHierarchy", 1, 15)) });
    REQUIRE(items.size() == 1);
    CHECK(items[0]["name"] == "twice");
    CHECK(items[0]["uri"] == "file:///p/Tools.endo");
    CHECK(items[0]["range"]["start"]["character"] == 0);

    // The file with the function is not open.
    auto const callers =
        ask({ sendRequest("callHierarchy/incomingCalls", Json { { "item", items[0] } }, 2) });
    REQUIRE(callers.size() == 1);
    CHECK(callers[0]["from"]["name"] == "user.endo");
    CHECK(callers[0]["fromRanges"][0]["start"]["character"] == 14);

    constexpr auto Source = std::string_view { "let one x = x\nlet two x = one (one x)\n" };
    auto const two = ask({ opened(Source), asked("prepareCallHierarchy", 1, 4) });
    auto const callees =
        ask({ opened(Source), sendRequest("callHierarchy/outgoingCalls", Json { { "item", two[0] } }, 2) });
    REQUIRE(callees.size() == 1);
    CHECK(callees[0]["to"]["name"] == "one");
    CHECK(callees[0]["fromRanges"].size() == 2);
}

TEST_CASE("Server: links to modules", "[lsp][links]")
{
    auto const links =
        run({ opened(User),
              sendRequest(
                  "textDocument/documentLink", Json { { "textDocument", Json { { "uri", Uri } } } }, 2) },
            files())
            .resultOf(2);
    REQUIRE(links.size() == 1);
    CHECK(links[0]["target"] == "file:///p/Tools.endo");
}

TEST_CASE("Server: how often a function is used", "[lsp][lens]")
{
    constexpr auto Source = std::string_view { "let one x = x\nlet a = one 1\nlet b = one 2\n" };
    auto const document = Json { { "textDocument", Json { { "uri", Uri } } } };
    auto const lenses =
        run({ opened(Source), sendRequest("textDocument/codeLens", document, 2) }).resultOf(2);
    REQUIRE(lenses.size() == 1);
    CHECK(!lenses[0].contains("command"));
    auto const command =
        run({ opened(Source), sendRequest("codeLens/resolve", lenses[0], 2) }).resultOf(2)["command"];
    CHECK(command["title"] == "2 references");
    CHECK(command["arguments"][2].size() == 2);
}
