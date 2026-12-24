// SPDX-License-Identifier: Apache-2.0
#include <editor-protocol/JsonTransport.hpp>

#include <utility>

#include <dap/DapChannel.hpp>

namespace endo::dap
{

namespace
{
    [[nodiscard]] nlohmann::json withBody(nlohmann::json message, nlohmann::json body)
    {
        if (!body.is_null())
            message["body"] = std::move(body);
        return message;
    }

    [[nodiscard]] nlohmann::json answerTo(Request const& request, bool isFulfilled)
    {
        return { { "type", "response" },
                 { "request_seq", request.seq },
                 { "command", request.command },
                 { "success", isFulfilled } };
    }
} // namespace

void DapChannel::respond(Request const& request, nlohmann::json body)
{
    auto const lock = std::scoped_lock { _mutex };
    send(withBody(answerTo(request, true), std::move(body)));
}

void DapChannel::refuse(Request const& request, std::string_view reason)
{
    auto answer = answerTo(request, false);
    answer["message"] = reason;
    // The client fills in `{name}` in a format; the reason can have braces of its own.
    answer["body"]["error"] = { { "id", 1 },
                                { "format", "{reason}" },
                                { "variables", { { "reason", reason } } } };
    auto const lock = std::scoped_lock { _mutex };
    send(std::move(answer));
}

void DapChannel::announce(std::string_view event, nlohmann::json body)
{
    auto message = withBody({ { "type", "event" }, { "event", event } }, std::move(body));
    auto const lock = std::scoped_lock { _mutex };
    if (_isHolding)
        _held.push_back(std::move(message));
    else
        send(std::move(message));
}

void DapChannel::answerFirst(std::function<void()> const& act)
{
    {
        auto const lock = std::scoped_lock { _mutex };
        _isHolding = true;
    }
    try
    {
        act();
    }
    catch (...)
    {
        release();
        throw;
    }
    release();
}

void DapChannel::release()
{
    auto const lock = std::scoped_lock { _mutex };
    _isHolding = false;
    for (auto& message: std::exchange(_held, {}))
        send(std::move(message));
}

void DapChannel::send(nlohmann::json message)
{
    message["seq"] = ++_lastSeq;
    editor_protocol::writeMessage(*_output, message);
}

} // namespace endo::dap
