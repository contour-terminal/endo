// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <editor-protocol/TestHelpers.hpp>

#include <lsp/StrictLspServer.hpp>

#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <nlohmann/json.hpp>

/// Helpers for the tests of the language server.
namespace endo::lsp::testing
{

using namespace editor_protocol;
using Json = nlohmann::json;

inline constexpr auto Uri = std::string_view { "file:///p/t.endo" };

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

    /// @return Why a request was refused; empty if it was not.
    [[nodiscard]] std::string errorOf(int id) const
    {
        for (auto const& each: answers)
            if (each.contains("error") && each["id"] == id)
                return each["error"]["message"].get<std::string>();
        return {};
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
[[nodiscard]] inline Session runText(std::string const& text,
                                     std::vector<core::platform::testing::FileEntry> const& files = {},
                                     frontend::EffectChecks effects = frontend::EffectChecks::Off)
{
    auto fs = core::platform::testing::InMemoryFileSystem {};
    for (auto const& file: files)
        std::ignore = fs.writeFile(file.path, file.content);
    auto input = std::istringstream { text };
    auto output = std::ostringstream {};
    auto const exitCode = StrictLspServer { input, output, fs, { "/lib" }, "1.2.3", effects }.run();
    auto written = std::istringstream { output.str() };
    return { .answers = readAllMessages(written), .exitCode = exitCode };
}

/// Runs a server over messages as they are.
[[nodiscard]] inline Session runRaw(std::vector<Json> const& messages,
                                    std::vector<core::platform::testing::FileEntry> const& files = {},
                                    frontend::EffectChecks effects = frontend::EffectChecks::Off)
{
    auto text = std::string {};
    for (auto const& message: messages)
        text += makeRpcMessage(message);
    return runText(text, files, effects);
}

/// Runs a server over messages between the usual first and last ones.
/// @param abilities What the editor says about itself in the first one.
[[nodiscard]] inline Session run(std::vector<Json> messages,
                                 std::vector<core::platform::testing::FileEntry> const& files = {},
                                 frontend::EffectChecks effects = frontend::EffectChecks::Off,
                                 Json const& abilities = Json::object())
{
    messages.insert(
        messages.begin(),
        { sendRequest("initialize", abilities, 1), sendNotification("initialized", Json::object()) });
    messages.push_back(sendRequest("shutdown", Json::object(), 99));
    messages.push_back(sendNotification("exit", Json::object()));
    return runRaw(messages, files, effects);
}

[[nodiscard]] inline Json opened(std::string_view source, std::string_view uri = Uri)
{
    return sendNotification(
        "textDocument/didOpen",
        Json { { "textDocument",
                 Json { { "uri", uri }, { "languageId", "endo" }, { "version", 1 }, { "text", source } } } });
}

[[nodiscard]] inline Json changed(std::string_view source, std::string_view uri = Uri)
{
    return sendNotification("textDocument/didChange",
                            Json { { "textDocument", Json { { "uri", uri }, { "version", 2 } } },
                                   { "contentChanges", Json::array({ Json { { "text", source } } }) } });
}

[[nodiscard]] inline Json asked(std::string const& method, int line, int character, int id = 2)
{
    return sendRequest("textDocument/" + method,
                       Json { { "textDocument", Json { { "uri", Uri } } },
                              { "position", Json { { "line", line }, { "character", character } } } },
                       id);
}

} // namespace endo::lsp::testing
