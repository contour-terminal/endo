// SPDX-License-Identifier: Apache-2.0
#include <editor-protocol/TestHelpers.hpp>

#include <lsp/MessageQueue.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace endo::editor_protocol;
using endo::lsp::MessageQueue;
using Json = nlohmann::json;

namespace
{

[[nodiscard]] Json changed(std::string_view uri, std::string_view text)
{
    return sendNotification("textDocument/didChange",
                            Json { { "textDocument", Json { { "uri", uri }, { "version", 2 } } },
                                   { "contentChanges", Json::array({ Json { { "text", text } } }) } });
}

[[nodiscard]] std::string textOf(std::vector<Json> const& messages)
{
    auto text = std::string {};
    for (auto const& message: messages)
        text += makeRpcMessage(message);
    return text;
}

/// @return Whether the first message is outdated once all others wait.
[[nodiscard]] bool isFirstOutdated(std::vector<Json> const& messages)
{
    auto input = std::istringstream { textOf(messages) };
    auto queue = MessageQueue { input };
    auto const first = queue.next();
    REQUIRE(first.has_value());
    queue.waitFor(messages.size() - 1);
    return queue.isOutdated(*first);
}

} // namespace

TEST_CASE("MessageQueue: messages come in their order", "[lsp]")
{
    auto const exit = sendNotification("exit", Json::object());
    auto input = std::istringstream { textOf({ changed("a", "1") }) + "Content-Length: 1\r\n\r\n{"
                                      + textOf({ exit }) + textOf({ changed("a", "behind exit") }) };
    auto queue = MessageQueue { input };
    CHECK(queue.next() == changed("a", "1"));
    auto const broken = queue.next();
    REQUIRE(broken.has_value());
    CHECK(broken->is_discarded());
    CHECK(queue.next() == exit);
    CHECK(queue.next() == std::nullopt);
    CHECK(queue.next() == std::nullopt);
}

TEST_CASE("MessageQueue: which changes are outdated", "[lsp]")
{
    auto const change = changed("a", "1");
    auto const later = changed("a", "2");
    auto const other = changed("b", "1");
    auto const request = sendRequest("textDocument/hover", Json::object(), 1);
    CHECK(isFirstOutdated({ change, later }));
    CHECK(isFirstOutdated({ change, other, later }));

    CHECK_FALSE(isFirstOutdated({ change }));
    CHECK_FALSE(isFirstOutdated({ change, other }));
    // The answer depends on the text.
    CHECK_FALSE(isFirstOutdated({ change, request, later }));
    CHECK_FALSE(isFirstOutdated({ change, sendNotification("textDocument/didSave", Json::object()), later }));
    // It brings no text.
    auto empty = later;
    empty["params"]["contentChanges"] = Json::array();
    CHECK_FALSE(isFirstOutdated({ change, empty }));
    CHECK_FALSE(isFirstOutdated({ request, later }));
}
