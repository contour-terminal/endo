// SPDX-License-Identifier: Apache-2.0
#include <editor-protocol/JsonTransport.hpp>

#include <lsp/MessageQueue.hpp>

#include <algorithm>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

namespace endo::lsp
{

using Json = nlohmann::json;

namespace
{
    /// @return Whether a message is the notification with this name.
    [[nodiscard]] bool isNotification(Json const& message, std::string_view method)
    {
        if (!message.is_object() || message.contains("id"))
            return false;
        auto const found = message.find("method");
        return found != message.end() && found->is_string() && found->get_ref<std::string const&>() == method;
    }

    /// @return The document whose whole text a message replaces; empty if it does not do that.
    [[nodiscard]] std::string changedDocument(Json const& message)
    {
        if (!isNotification(message, "textDocument/didChange"))
            return {};
        // What is not as it should be replaces nothing.
        auto const uri = message.value(Json::json_pointer { "/params/textDocument/uri" }, Json {});
        auto const changes = message.value(Json::json_pointer { "/params/contentChanges" }, Json {});
        if (!uri.is_string() || !changes.is_array() || changes.empty() || !changes.back().is_object())
            return {};
        auto const text = changes.back().find("text");
        return text != changes.back().end() && text->is_string() ? uri.get<std::string>() : std::string {};
    }
} // namespace

MessageQueue::MessageQueue(std::istream& input): _thread { [this, &input] { read(input); } }
{
}

MessageQueue::~MessageQueue()
{
    _thread.join();
}

void MessageQueue::read(std::istream& input)
{
    auto isLast = false;
    while (!isLast)
    {
        auto const text = editor_protocol::readMessageBody(input);
        // The length is known also if the text makes no sense, so the next message can be read.
        auto message = text ? Json::parse(*text, nullptr, false) : Json {};
        isLast = !text || isNotification(message, "exit");
        {
            auto const lock = std::scoped_lock { _mutex };
            if (text)
                _waiting.push_back(std::move(message));
            _hasEnded = isLast;
        }
        _hasChanged.notify_all();
    }
}

std::optional<Json> MessageQueue::next()
{
    auto lock = std::unique_lock { _mutex };
    _hasChanged.wait(lock, [this] { return _hasEnded || !_waiting.empty(); });
    if (_waiting.empty())
        return std::nullopt;
    auto message = std::move(_waiting.front());
    _waiting.pop_front();
    return message;
}

bool MessageQueue::isOutdated(Json const& message)
{
    auto const document = changedDocument(message);
    if (document.empty())
        return false;
    auto const lock = std::scoped_lock { _mutex };
    auto later = _waiting | std::views::transform(&changedDocument)
                 | std::views::take_while([](std::string const& each) { return !each.empty(); });
    return std::ranges::any_of(later, [&](std::string const& each) { return each == document; });
}

void MessageQueue::waitFor(std::size_t count)
{
    auto lock = std::unique_lock { _mutex };
    _hasChanged.wait(lock, [&] { return _hasEnded || _waiting.size() >= count; });
}

} // namespace endo::lsp
