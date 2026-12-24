// SPDX-License-Identifier: Apache-2.0
#include <editor-protocol/TestHelpers.hpp>

#include <lsp/FileUri.hpp>
#include <lsp/StrictLspServer.hpp>

#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <format>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <frontend/Fixes.hpp>
#include <ide/TestAnalysis.hpp>
#include <nlohmann/json.hpp>

using namespace endo::editor_protocol;
using core::platform::testing::FileEntry;
using core::platform::testing::InMemoryFileSystem;
using endo::frontend::applyFixes;
using endo::frontend::EffectChecks;
using endo::ide::testing::marked;
using endo::lsp::pathFromUri;
using endo::lsp::StrictLspServer;
using Json = nlohmann::json;

namespace
{

constexpr auto Uri = std::string_view { "file:///p/t.endo" };

/// What a server answers to some messages, and how it ends.
struct Session
{
    std::vector<Json> answers;
    int exitCode = 0;

    /// @return The result of a request; null if there is none.
    [[nodiscard]] Json resultOf(int id) const
    {
        for (auto const& each: answers)
            if (each.contains("result") && each["id"] == id)
                return each["result"];
        return nullptr;
    }

    /// @return The diagnostics that were sent last for a document.
    [[nodiscard]] Json diagnosticsOf(std::string_view uri) const
    {
        auto last = Json {};
        for (auto const& each: answers)
            if (each.value("method", "") == "textDocument/publishDiagnostics"
                && each["params"]["uri"].get<std::string>() == uri)
                last = each["params"]["diagnostics"];
        return last;
    }
};

/// Runs a server over what an editor writes.
[[nodiscard]] Session runText(std::string const& text,
                              std::vector<FileEntry> const& files = {},
                              EffectChecks effects = EffectChecks::Off)
{
    auto fs = InMemoryFileSystem {};
    for (auto const& file: files)
        std::ignore = fs.writeFile(file.path, file.content);
    auto input = std::istringstream { text };
    auto output = std::ostringstream {};
    auto const exitCode = StrictLspServer { input, output, fs, { "/lib" }, "1.2.3", effects }.run();
    auto written = std::istringstream { output.str() };
    return { .answers = readAllMessages(written), .exitCode = exitCode };
}

/// Runs a server over messages as they are.
[[nodiscard]] Session runRaw(std::vector<Json> const& messages,
                             std::vector<FileEntry> const& files = {},
                             EffectChecks effects = EffectChecks::Off)
{
    auto text = std::string {};
    for (auto const& message: messages)
        text += makeRpcMessage(message);
    return runText(text, files, effects);
}

/// Runs a server over messages between the usual first and last ones.
[[nodiscard]] Session run(std::vector<Json> messages,
                          std::vector<FileEntry> const& files = {},
                          EffectChecks effects = EffectChecks::Off)
{
    messages.insert(
        messages.begin(),
        { sendRequest("initialize", Json::object(), 1), sendNotification("initialized", Json::object()) });
    messages.push_back(sendRequest("shutdown", Json::object(), 99));
    messages.push_back(sendNotification("exit", Json::object()));
    return runRaw(messages, files, effects);
}

[[nodiscard]] Json opened(std::string_view source, std::string_view uri = Uri)
{
    return sendNotification(
        "textDocument/didOpen",
        Json { { "textDocument",
                 Json { { "uri", uri }, { "languageId", "endo" }, { "version", 1 }, { "text", source } } } });
}

[[nodiscard]] Json changed(std::string_view source, std::string_view uri = Uri)
{
    return sendNotification("textDocument/didChange",
                            Json { { "textDocument", Json { { "uri", uri }, { "version", 2 } } },
                                   { "contentChanges", Json::array({ Json { { "text", source } } }) } });
}

[[nodiscard]] Json asked(std::string const& method, int line, int character, int id = 2)
{
    return sendRequest("textDocument/" + method,
                       Json { { "textDocument", Json { { "uri", Uri } } },
                              { "position", Json { { "line", line }, { "character", character } } } },
                       id);
}

/// Opens a source and asks about the place of its `^`, which is in a source without other characters than
/// those of ASCII in front of it on its line.
[[nodiscard]] Json answerAt(std::string const& method,
                            std::string_view text,
                            std::vector<FileEntry> const& files = {})
{
    auto const [source, position] = marked(text);
    return run({ opened(source),
                 asked(method, static_cast<int>(position.line) - 1, static_cast<int>(position.column) - 1) },
               files)
        .resultOf(2);
}

[[nodiscard]] std::string hoverAt(std::string_view text)
{
    auto const answer = answerAt("hover", text);
    return answer.is_null() ? "nothing" : answer["contents"]["value"].get<std::string>();
}

/// @return `uri line:character` of the definition.
[[nodiscard]] std::string definitionAt(std::string_view text, std::vector<FileEntry> const& files = {})
{
    auto const answer = answerAt("definition", text, files);
    if (answer.is_null())
        return "nothing";
    auto const& start = answer["range"]["start"];
    return std::format("{} {}:{}",
                       answer["uri"].get<std::string>(),
                       start["line"].get<int>(),
                       start["character"].get<int>());
}

[[nodiscard]] bool offers(Json const& items, std::string_view label)
{
    return std::ranges::any_of(items,
                               [&](Json const& item) { return item["label"].get<std::string>() == label; });
}

/// A place as the protocol has it.
struct ProtocolPlace
{
    int line = 0;
    int character = 0;
};

/// @return The request for the corrections between two places.
/// @param context What the editor says besides.
[[nodiscard]] Json askedForActions(ProtocolPlace start, ProtocolPlace end, Json context = Json::object())
{
    auto const toJson = [](ProtocolPlace place) {
        return Json { { "line", place.line }, { "character", place.character } };
    };
    context.emplace("diagnostics", Json::array());
    return sendRequest("textDocument/codeAction",
                       Json { { "textDocument", Json { { "uri", Uri } } },
                              { "range", Json { { "start", toJson(start) }, { "end", toJson(end) } } },
                              { "context", std::move(context) } },
                       2);
}

/// A module, whose functions have to declare their effects.
constexpr auto ToolsUri = std::string_view { "file:///p/Tools.endo" };

/// @return What is found in the module with effects.
[[nodiscard]] std::vector<endo::frontend::Diagnostic> diagnosticsOfModule(std::string_view source)
{
    auto workspace = endo::ide::testing::Workspace { {}, EffectChecks::On };
    auto const analysis = workspace.analyzer().analyze("/p/Tools.endo", std::string { source });
    return analysis.diagnostics() | std::ranges::to<std::vector>();
}

constexpr auto WholeFile = ProtocolPlace { .line = 999, .character = 0 };

/// Opens a source where effects are checked, and asks for all corrections.
[[nodiscard]] Json actionsIn(std::string_view source, std::string_view uri = Uri)
{
    auto request = askedForActions({}, WholeFile);
    request["params"]["textDocument"]["uri"] = uri;
    return run({ opened(source, uri), request }, {}, EffectChecks::On).resultOf(2);
}

/// @return A text after the changes of an action, made as an editor does.
[[nodiscard]] std::string changedBy(Json const& action, std::string source, std::string_view uri = Uri)
{
    // How many bytes of UTF-8 a character has.
    auto const lengthFrom = [](unsigned char first) {
        if (first >= 0xF0)
            return 4;
        if (first >= 0xE0)
            return 3;
        return first >= 0xC0 ? 2 : 1;
    };
    auto const offsetOf = [&](Json const& place) {
        auto offset = std::size_t { 0 };
        for ([[maybe_unused]] auto const line: std::views::iota(0, place["line"].get<int>()))
            offset = source.find('\n', offset) + 1;
        auto units = place["character"].get<int>();
        while (units > 0)
        {
            // Four bytes of UTF-8 are two units, and all shorter ones are one.
            auto const length = lengthFrom(static_cast<unsigned char>(source.at(offset)));
            offset += static_cast<std::size_t>(length);
            units -= length == 4 ? 2 : 1;
        }
        return offset;
    };
    // The last one first, so that the places of the others stay.
    auto edits = action["edit"]["changes"][std::string { uri }].get<std::vector<Json>>();
    for (auto const& edit: edits | std::views::reverse)
    {
        auto const start = offsetOf(edit["range"]["start"]);
        source.replace(start, offsetOf(edit["range"]["end"]) - start, edit["newText"].get<std::string>());
    }
    return source;
}

} // namespace

// {{{ The connection

TEST_CASE("Server: it announces the functions that it has", "[lsp][lifecycle]")
{
    auto const capabilities = run({}).resultOf(1)["capabilities"];
    auto names = std::vector<std::string> {};
    for (auto const& [name, value]: capabilities.items())
        names.push_back(name);
    CHECK(names
          == std::vector<std::string> { "codeActionProvider",
                                        "completionProvider",
                                        "definitionProvider",
                                        "documentFormattingProvider",
                                        "hoverProvider",
                                        "textDocumentSync" });
    CHECK(capabilities["textDocumentSync"]["change"] == 1);
    CHECK(capabilities.value("codeActionProvider", Json {})
          == Json { { "codeActionKinds", Json::array({ "quickfix" }) } });
}

TEST_CASE("Server: the start and the end of a connection", "[lsp][lifecycle]")
{
    CHECK(run({}).exitCode == 0);
    auto const cut = runRaw({ sendRequest("initialize", Json::object()) });
    CHECK(cut.exitCode == 1);
    CHECK(cut.answers.front()["result"]["serverInfo"]["version"] == "1.2.3");
    CHECK(runRaw({ sendRequest("initialize", Json::object()), sendNotification("exit", Json::object()) })
              .exitCode
          == 1);
    auto const early = runRaw({ asked("hover", 0, 0) });
    REQUIRE(early.answers.size() == 1);
    CHECK(early.answers.front()["error"]["code"] == -32002);
    auto const late = runRaw({ sendRequest("initialize", Json::object(), 1),
                               sendRequest("shutdown", Json::object(), 2),
                               asked("hover", 0, 0, 3) });
    CHECK(late.answers.back()["error"]["code"] == -32600);
}

TEST_CASE("Server: requests that it cannot answer", "[lsp][lifecycle]")
{
    auto const session = run({ asked("references", 0, 0, 2),
                               sendRequest("textDocument/hover", Json::object(), 3),
                               sendRequest("textDocument/hover", Json(nullptr), 4),
                               sendNotification("textDocument/didOpen", Json::object()),
                               sendNotification("$/unknown", Json::object()),
                               asked("hover", 0, 0, 5) });
    auto const codeOf = [&](int id) {
        auto const found = std::ranges::find_if(
            session.answers, [&](Json const& each) { return each.contains("error") && each["id"] == id; });
        return found == session.answers.end() ? 0 : (*found)["error"]["code"].get<int>();
    };
    CHECK(codeOf(2) == -32601);
    CHECK(codeOf(3) == -32602);
    CHECK(codeOf(4) == -32602);
    // No document is open.
    CHECK(codeOf(5) == 0);
    CHECK(session.resultOf(5).is_null());
    CHECK(session.exitCode == 0);
}

TEST_CASE("Server: messages that cannot be read", "[lsp][lifecycle]")
{
    auto const front = makeRpcMessage(sendRequest("initialize", Json::object(), 1));
    auto const back = makeRpcMessage(sendRequest("shutdown", Json::object(), 9))
                      + makeRpcMessage(sendNotification("exit", Json::object()));
    auto const session =
        runText(front + "Content-Length: 5\r\n\r\n{\"a\":" + makeRpcMessage(Json::array({ 1 })) + back);
    REQUIRE(session.answers.size() == 4);
    CHECK(session.answers[1]["error"]["code"] == -32700);
    CHECK(session.answers[1]["id"].is_null());
    CHECK(session.answers[2]["error"]["code"] == -32600);
    CHECK(session.exitCode == 0);
}

TEST_CASE("Server: what comes at the wrong time", "[lsp][lifecycle]")
{
    auto const twice = run({ sendRequest("initialize", Json::object(), 2) });
    CHECK(twice.answers[1]["error"]["code"] == -32600);
    // After the shutdown, only the end counts.
    auto const late = runRaw({ sendRequest("initialize", Json::object(), 1),
                               sendRequest("shutdown", Json::object(), 2),
                               opened("let = 1"),
                               sendNotification("exit", Json::object()) });
    CHECK(late.answers.size() == 2);
    CHECK(late.exitCode == 0);
    // A change of a document that is not open does not open it.
    auto const closed = run({ changed("let = 1"), asked("hover", 0, 0) });
    CHECK(closed.diagnosticsOf(Uri).is_null());
    CHECK(closed.resultOf(2).is_null());
}

TEST_CASE("Server: text that is not UTF-8 does not end it", "[lsp][lifecycle]")
{
    auto const files = std::vector<FileEntry> { { .path = "/p/Tools.endo",
                                                  .content = "/// Gr\xF6\xDF"
                                                             "e.\nlet twice n = n * 2\n" } };
    auto const session = run({ opened("import Tools\nlet a = Tools.twice 1"),
                               asked("hover", 1, 16, 2),
                               asked("definition", 1, 16, 3),
                               asked("completion", 1, 14, 4),
                               asked("hover", 1, 0, 5) },
                             files);
    CHECK(session.exitCode == 0);
    CHECK(session.resultOf(5).contains("contents"));

    auto output = std::ostringstream {};
    writeMessage(output, Json { { "text", "Gr\xF6\xDF" } });
    auto written = std::istringstream { output.str() };
    CHECK(readMessage(written).value()["text"] == "Gr\uFFFD\uFFFD");
}

TEST_CASE("Server: it asks to be told about files if the editor can do that", "[lsp][lifecycle]")
{
    auto const asks = [](Json const& params) {
        return std::ranges::any_of(
            runRaw({ sendRequest("initialize", params), sendNotification("initialized", Json::object()) })
                .answers,
            [](Json const& each) { return each.value("method", "") == "client/registerCapability"; });
    };
    CHECK_FALSE(asks(Json::object()));
    CHECK(asks(Json::parse(
        R"({"capabilities": {"workspace": {"didChangeWatchedFiles": {"dynamicRegistration": true}}}})")));
}

// }}}
// {{{ Diagnostics

TEST_CASE("Server: diagnostics of a document", "[lsp][diagnostics]")
{
    CHECK(run({ opened("println 42") }).diagnosticsOf(Uri) == Json::array());
    auto const unused = run({ opened("let x = 42") }).diagnosticsOf(Uri);
    REQUIRE(unused.size() == 1);
    CHECK(unused[0]["severity"] == 2);
    auto const broken = run({ opened("let x = 1\nlet = 2") }).diagnosticsOf(Uri);
    REQUIRE(broken.size() == 1);
    CHECK(broken[0]["severity"] == 1);
    CHECK(broken[0]["source"] == "endo");
    CHECK(broken[0]["range"]["start"]["line"] == 1);
    CHECK(broken[0]["range"]["start"] != broken[0]["range"]["end"]);
    auto const unknown = run({ opened("let x = lenght [1]") }).diagnosticsOf(Uri);
    REQUIRE(unknown.size() == 1);
    CHECK(unknown[0]["message"] == "unknown name 'lenght'\nhint: did you mean 'length'?");
}

TEST_CASE("Server: diagnostics follow the changes", "[lsp][diagnostics]")
{
    auto const repaired = run({ opened("let = 2"), changed("println 2") });
    CHECK(repaired.diagnosticsOf(Uri) == Json::array());
    auto const closed = run(
        { opened("let = 2"),
          sendNotification("textDocument/didClose", Json { { "textDocument", Json { { "uri", Uri } } } }) });
    CHECK(closed.diagnosticsOf(Uri) == Json::array());
}

TEST_CASE("Server: a note is a part of its error", "[lsp][diagnostics]")
{
    auto const found = run({ opened("import Nowhere") }).diagnosticsOf(Uri);
    REQUIRE(found.size() == 1);
    REQUIRE(found[0]["relatedInformation"].size() == 1);
    CHECK(found[0]["relatedInformation"][0]["message"].get<std::string>().contains("/p/Nowhere.endo"));
}

TEST_CASE("Server: places count UTF-16 units", "[lsp][diagnostics]")
{
    // The first character is two units, the second is one.
    auto const session = run({ opened("let a = \"\U0001F600\u00E4\" + nope"),
                               asked("definition", 1, 8),
                               asked("hover", 0, 4, 3) });
    auto const found = session.diagnosticsOf(Uri);
    REQUIRE(found.size() == 1);
    CHECK(found[0]["range"]["start"]["character"] == 16);
    CHECK(found[0]["range"]["end"]["character"] == 20);

    auto const later = run({ opened("let a = 1\nlet b = (\"\U0001F600\", a)"), asked("definition", 1, 15) });
    CHECK(later.resultOf(2)["range"]["start"]["line"] == 0);
}

// }}}
// {{{ Modules

TEST_CASE("Server: a module that is open counts as it is in the editor", "[lsp][modules]")
{
    constexpr auto Tools = std::string_view { "file:///p/Tools.endo" };
    auto const files = std::vector<FileEntry> { { .path = "/p/Tools.endo", .content = "let old = 1\n" } };
    constexpr auto Source = std::string_view { "import Tools\nprintln Tools.fresh" };
    CHECK(run({ opened(Source) }, files).diagnosticsOf(Uri).size() == 1);
    CHECK(run({ opened("let fresh = 1", Tools), opened(Source) }, files).diagnosticsOf(Uri).empty());
    // Documents that import it are analysed again.
    CHECK(run({ opened(Source), opened("let old = 1", Tools), changed("let fresh = 1", Tools) }, files)
              .diagnosticsOf(Uri)
              .empty());
    // Without saving it, closing it brings back the file.
    auto const close =
        sendNotification("textDocument/didClose", Json { { "textDocument", Json { { "uri", Tools } } } });
    CHECK(run({ opened("let fresh = 1", Tools), opened(Source), close }, files).diagnosticsOf(Uri).size()
          == 1);
}

// }}}
// {{{ Hover

TEST_CASE("Server: hover", "[lsp][hover]")
{
    CHECK(hoverAt("le^t x = 1").contains("Defines a value or function"));
    CHECK(hoverAt("let f = f^un x -> x + 1").contains("without a name"));
    CHECK(hoverAt("let x = So^me 1") == "```endo\ncase Some: i64 -> option<i64>\n```");
    CHECK(hoverAt("let x = [1] |^> length").contains("Passes a value"));
    CHECK(hoverAt("let x  ^  = 1") == "nothing");
    CHECK(hoverAt("let x^ = 42") == "```endo\nlet x: i64\n```");
    CHECK(hoverAt("let x = 42\nlet y = x^") == "```endo\nlet x: i64\n```");
    CHECK(hoverAt("let add a b = a + b\nadd^ 1 2").contains("let add: i64 -> i64 -> i64"));
    CHECK(hoverAt("let f (na^me: str) = name").contains("name: str"));
    CHECK(hoverAt("let mut n^ = 1\nn <- 2").contains("let mut n: i64"));
    CHECK(hoverAt("let export A^ = \"a\"").contains("let export A: str"));
    CHECK(hoverAt("type P = { x: i64 }\nlet p = { x = 1 }\nlet q = p^") == "```endo\nlet p: P\n```");
    CHECK(hoverAt("println^ 1").contains("Uses `console`"));
    auto const answer = answerAt("hover", "let x = 42\nlet y = x^");
    CHECK(answer["range"]["start"] == Json { { "line", 1 }, { "character", 8 } });
    CHECK(answer["range"]["end"] == Json { { "line", 1 }, { "character", 9 } });
    CHECK(run({ opened("let x = 1"), asked("hover", 9, 9) }).resultOf(2).is_null());
}

// }}}
// {{{ Corrections

TEST_CASE("Server: it writes a missing uses line", "[lsp][actions]")
{
    constexpr auto Source = std::string_view { "let x = 1\nprintln x\n" };
    auto const session =
        run({ opened(Source), askedForActions({ .line = 1, .character = 2 }, { .line = 1, .character = 2 }) },
            {},
            EffectChecks::On);
    auto const actions = session.resultOf(2);
    REQUIRE(actions.size() == 1);
    auto const& action = actions[0];
    CHECK(action["title"] == "write before the first statement: uses console");
    CHECK(action["kind"] == "quickfix");
    CHECK(action["isPreferred"] == true);
    CHECK(action["diagnostics"] == session.diagnosticsOf(Uri));
    CHECK(changedBy(action, std::string { Source }) == "uses console\n\nlet x = 1\nprintln x\n");
}

TEST_CASE("Server: a correction counts UTF-16 units", "[lsp][actions]")
{
    constexpr auto Source = std::string_view { "(* \U0001F600\u00E4 *) let f (x: i64): unit = println x\n" };
    auto const actions = actionsIn(Source, ToolsUri);
    REQUIRE(actions.size() == 1);
    CHECK(changedBy(actions[0], std::string { Source }, ToolsUri)
          == applyFixes(Source, diagnosticsOfModule(Source)));
}

TEST_CASE("Server: a correction keeps the line breaks of the file", "[lsp][actions]")
{
    auto const actions = actionsIn("println 1\r\nprintln 2\r\n");
    REQUIRE(actions.size() == 1);
    CHECK(changedBy(actions[0], "println 1\r\nprintln 2\r\n")
          == "uses console\r\n\r\nprintln 1\r\nprintln 2\r\n");
}

TEST_CASE("Server: a correction also changes the callers", "[lsp][actions]")
{
    auto const source = std::string { "let f (x: i64): unit = println x\nlet g (x: i64): unit = f x\n" };
    auto const actions = actionsIn(source, ToolsUri);
    REQUIRE(actions.size() == 1);
    CHECK(changedBy(actions[0], source, ToolsUri)
          == "let f (x: i64): unit\n    uses console = println x\n"
             "let g (x: i64): unit\n    uses console = f x\n");
}

TEST_CASE("Server: no action without a certain correction", "[lsp][actions]")
{
    auto const messagesOf = [](std::string_view source) {
        auto text = std::string {};
        for (auto const& each: run({ opened(source) }, {}, EffectChecks::On).diagnosticsOf(Uri))
            text += each["message"].get<std::string>() + "\n";
        return text;
    };
    for (auto const source: {
             std::string_view { "uses none\n\nprintln 1\n" },
             std::string_view { "uses console\n\nlet f (g: i64 -> unit uses none) = g 1\nf println\n" },
             std::string_view { "let mut n = 0\nlet f (x: i64) =\n    while true do ignore x\nf 1\n" },
             std::string_view { "ignore lenght\n" },
         })
    {
        INFO(source);
        CHECK(actionsIn(source) == Json::array());
        CHECK(messagesOf(source).contains("hint: "));
    }
}

TEST_CASE("Server: which corrections are asked for", "[lsp][actions]")
{
    auto const answer = [](Json const& request, EffectChecks effects = EffectChecks::On) {
        return run({ opened("ignore 1\nprintln 1\n"), request }, {}, effects).resultOf(2);
    };
    // The place is not where the mistake is.
    CHECK(answer(askedForActions({}, { .line = 0, .character = 4 })) == Json::array());
    auto const only = [](std::string_view kind) {
        return askedForActions({}, WholeFile, Json { { "only", Json::array({ kind }) } });
    };
    CHECK(answer(only("quickfix")).size() == 1);
    CHECK(answer(only("")).size() == 1);
    // Some editors write what they leave out as null.
    CHECK(answer(askedForActions({}, WholeFile, Json { { "only", nullptr } })).size() == 1);
    CHECK(answer(only("refactor")) == Json::array());
    CHECK(answer(askedForActions({}, WholeFile), EffectChecks::Off) == Json::array());
    // A document that is not open has none.
    CHECK(run({ askedForActions({}, WholeFile) }, {}, EffectChecks::On).resultOf(2) == Json::array());
}

TEST_CASE("Server: a correction says for which version it is", "[lsp][actions]")
{
    auto const answer = [](Json const& capabilities) {
        auto const params = Json { { "capabilities", capabilities } };
        return runRaw({ sendRequest("initialize", params, 1),
                        opened("println 1"),
                        changed("println 2"),
                        askedForActions({}, WholeFile) },
                      {},
                      EffectChecks::On)
            .resultOf(2);
    };
    auto const withVersion =
        answer(Json::parse(R"({"workspace":{"workspaceEdit":{"documentChanges":true}}})"));
    REQUIRE(withVersion.size() == 1);
    auto const& edit = withVersion[0]["edit"];
    CHECK_FALSE(edit.contains("changes"));
    REQUIRE(edit["documentChanges"].size() == 1);
    CHECK(edit["documentChanges"][0]["textDocument"] == Json { { "uri", Uri }, { "version", 2 } });
    CHECK(edit["documentChanges"][0]["edits"][0]["newText"] == "uses console\n\n");
    // An editor that does not know that gets the plain form.
    auto const plain = answer(Json::object());
    REQUIRE(plain.size() == 1);
    CHECK_FALSE(plain[0]["edit"].contains("documentChanges"));
    CHECK(plain[0]["edit"]["changes"][std::string { Uri }].size() == 1);
}

TEST_CASE("Server: hover shows effects if they are checked", "[lsp][hover]")
{
    auto const messages =
        std::vector { opened("uses console\n\nlet say (x: i64) = println x\nsay 1"), asked("hover", 3, 1) };
    CHECK(run(messages, {}, EffectChecks::On).resultOf(2)["contents"]["value"]
          == "```endo\nlet say : (x: i64) -> unit uses console\n```");
    CHECK(run(messages).resultOf(2)["contents"]["value"] == "```endo\nlet say: i64 -> unit\n```");
}

// }}}
// {{{ Definition

TEST_CASE("Server: definition", "[lsp][definition]")
{
    CHECK(definitionAt("let x = 42\nprintln x^") == "file:///p/t.endo 0:4");
    CHECK(definitionAt("let f x = x\nf^ 1") == "file:///p/t.endo 0:4");
    CHECK(definitionAt("let f name = na^me") == "file:///p/t.endo 0:6");
    CHECK(definitionAt("let y = let x = 1 in x^ + 1") == "file:///p/t.endo 0:12");
    CHECK(definitionAt("let f = fun n -> n^ + 1") == "file:///p/t.endo 0:12");
    CHECK(definitionAt("let x =  ^  1") == "nothing");
    CHECK(definitionAt("let x = nope^") == "nothing");
    CHECK(definitionAt("let x = 1\nlet f x = x^") == "file:///p/t.endo 1:6");
    CHECK(definitionAt("let name = \"a\"\nprintln $\"{na^me}\"") == "file:///p/t.endo 0:4");
    constexpr auto Point = std::string_view { "type P = { x: i64; y: i64 }\n" };
    CHECK(definitionAt(std::format("{}let f (p: P) = p.^x", Point)) == "file:///p/t.endo 0:11");
    CHECK(definitionAt(std::format("{}let p = {{ x = 1; y^ = 2 }}", Point)) == "file:///p/t.endo 0:19");
    CHECK(definitionAt(std::format("{}let f (p: P) = {{ p^ with x = 1 }}", Point)) == "file:///p/t.endo 1:7");
    CHECK(definitionAt(std::format("{}let f (p: P) = {{ p with x^ = 1 }}", Point))
          == "file:///p/t.endo 0:11");
    CHECK(definitionAt("let x = 1\nlet xs = x^ :: [2]") == "file:///p/t.endo 0:4");
}

TEST_CASE("Server: a definition in another file", "[lsp][definition]")
{
    auto const files = std::vector<FileEntry> {
        { .path = "/lib/My Tools/Text.endo", .content = "" },
        { .path = "/p/Tools.endo", .content = "(* \U0001F600 *) let twice n = n * 2\n" },
    };
    CHECK(definitionAt("import Tools\nlet a = Tools.tw^ice 1", files) == "file:///p/Tools.endo 0:13");
    CHECK(definitionAt("println^ 1", files) == "nothing");
}

// }}}
// {{{ Completion

TEST_CASE("Server: completion", "[lsp][completion]")
{
    auto const names = answerAt("completion", "let myVar = 1\nlet x = my^");
    CHECK(offers(names, "myVar"));
    CHECK(offers(names, "println"));
    CHECK(offers(names, "match"));
    auto const item = *std::ranges::find_if(names, [](Json const& each) { return each["label"] == "myVar"; });
    CHECK(item["detail"] == "i64");
    CHECK(item["textEdit"]["newText"] == "myVar");
    CHECK(item["textEdit"]["range"]
          == Json::parse(R"({"start": {"line": 1, "character": 8}, "end": {"line": 1, "character": 10}})"));

    CHECK(offers(answerAt("completion", "let n = Option.^"), "map"));
    auto const fields = answerAt("completion", "type P = { x: i64 }\nlet f (p: P) = p.^");
    CHECK(offers(fields, "x"));
    CHECK_FALSE(offers(fields, "println"));
    CHECK(
        offers(answerAt("completion", "import ^", { { .path = "/p/Tools.endo", .content = "" } }), "Tools"));
    CHECK(answerAt("completion", "# ^") == Json::array());
}

TEST_CASE("Server: a space asks for candidates only where some are expected", "[lsp][completion]")
{
    auto const countBehind = [](std::string_view source) {
        auto request = asked("completion", 0, static_cast<int>(source.size()));
        request["params"]["context"] = Json { { "triggerKind", 2 }, { "triggerCharacter", " " } };
        return run({ opened(source), request }).resultOf(2).size();
    };
    CHECK(countBehind("let x = [1] |> ") > 0);
    CHECK(countBehind("let x = ") == 0);
}

TEST_CASE("Server: the text of a candidate comes when it is asked for", "[lsp][completion]")
{
    auto const resolved =
        run({ sendRequest("completionItem/resolve",
                          Json { { "label", "println" }, { "data", Json { { "builtin", "println" } } } },
                          2),
              sendRequest("completionItem/resolve", Json { { "label", "mine" } }, 3) });
    CHECK(resolved.resultOf(2)["documentation"]["value"].get<std::string>().starts_with("Uses `console`"));
    CHECK(resolved.resultOf(3) == Json { { "label", "mine" } });
}

// }}}
// {{{ URIs

TEST_CASE("Server: paths in URIs", "[lsp][uri]")
{
    CHECK(pathFromUri("file:///p/a%20b.endo") == "/p/a b.endo");
    CHECK(pathFromUri("file:///p/%C3%A4.endo").generic_u8string() == u8"/p/\u00E4.endo");
    CHECK(pathFromUri("file:///C:/x.endo").generic_string() == "C:/x.endo");
    CHECK(pathFromUri("file:///c%3A/x.endo").generic_string() == "c:/x.endo");
    CHECK(pathFromUri("file://localhost/p/x.endo") == "/p/x.endo");
    CHECK(pathFromUri("file://localhost/C:/x.endo").generic_string() == "C:/x.endo");
    CHECK(pathFromUri("file://host/x.endo") == "//host/x.endo");
    CHECK(pathFromUri("file:///p/100%.endo") == "/p/100%.endo");
    CHECK(pathFromUri("untitled:Untitled-1").empty());
}

TEST_CASE("Server: a document without a file", "[lsp][uri]")
{
    constexpr auto Untitled = std::string_view { "untitled:Untitled-1" };
    auto request = asked("definition", 1, 8);
    request["params"]["textDocument"]["uri"] = Untitled;
    auto const session = run({ opened("let x = 1\nprintln x", Untitled), request });
    CHECK(session.diagnosticsOf(Untitled) == Json::array());
    CHECK(session.resultOf(2)["uri"].get<std::string>() == Untitled);
}

// }}}

TEST_CASE("Server: formatting is one edit of the whole text, and none for a mistake", "[lsp][formatting]")
{
    auto const formattingOf = [](std::string_view source) {
        auto const request = sendRequest(
            "textDocument/formatting",
            Json { { "textDocument", Json { { "uri", Uri } } }, { "options", Json { { "tabSize", 4 } } } },
            2);
        return run({ opened(source), request }).resultOf(2);
    };

    // The end of the range is counted in UTF-16 units: the last line has two for its one emoji.
    auto const edits = formattingOf("let   x = 1\nlet s = \"\xF0\x9F\x98\x80\"");
    REQUIRE(edits.size() == 1);
    CHECK(edits[0]["newText"] == "let x = 1\nlet s = \"\xF0\x9F\x98\x80\"\n");
    CHECK(edits[0]["range"]["start"] == Json { { "line", 0 }, { "character", 0 } });
    CHECK(edits[0]["range"]["end"] == Json { { "line", 1 }, { "character", 12 } });

    CHECK(formattingOf("let = 1\n") == Json::array());
    CHECK(formattingOf("let x = 1\n") == Json::array());
}
