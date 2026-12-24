// SPDX-License-Identifier: Apache-2.0
#include <editor-protocol/JsonTransport.hpp>

#include <utility>

#include <dap/DapChannel.hpp>

namespace endo::dap
{

void DapChannel::respond(Request const& request, nlohmann::json body)
{
    send({ { "type", "response" },
           { "request_seq", request.seq },
           { "command", request.command },
           { "success", true } },
         std::move(body));
}

void DapChannel::refuse(Request const& request, std::string_view reason)
{
    // The client fills in `{name}` in a format; the text can have braces of its own.
    send({ { "type", "response" },
           { "request_seq", request.seq },
           { "command", request.command },
           { "success", false },
           { "message", reason } },
         { { "error",
             { { "id", 1 },
               { "format", "{reason}" },
               { "variables", { { "reason", reason } } },
               { "showUser", true } } } });
}

void DapChannel::announce(std::string_view event, nlohmann::json body)
{
    send({ { "type", "event" }, { "event", event } }, std::move(body));
}

void DapChannel::send(nlohmann::json message, nlohmann::json body)
{
    if (!body.is_null())
        message["body"] = std::move(body);
    auto const lock = std::scoped_lock { _mutex };
    message["seq"] = ++_lastSeq;
    editor_protocol::writeMessage(*_output, message);
}

} // namespace endo::dap
