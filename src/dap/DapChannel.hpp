// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <mutex>
#include <ostream>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace endo::dap
{

/// A request of a client, as far as an answer needs it.
struct Request
{
    int seq = 0;         ///< Its number.
    std::string command; ///< What is asked for.
};

/// Sends messages to the client and numbers them. Can be used from several threads at once.
class DapChannel
{
  public:
    /// @param output Where the messages go. Must outlive this object, and nobody else may write to it.
    explicit DapChannel(std::ostream& output): _output { &output } {}

    /// Answers a request that was fulfilled.
    /// @param request The request.
    /// @param body What it asked for; `null` if there is nothing to say.
    void respond(Request const& request, nlohmann::json body = nullptr);

    /// Answers a request that was not.
    /// @param request The request.
    /// @param reason Why not, for the user.
    void refuse(Request const& request, std::string_view reason);

    /// Tells the client that something has happened.
    /// @param event Its name in the protocol.
    /// @param body What belongs to it; `null` if there is nothing.
    void announce(std::string_view event, nlohmann::json body = nullptr);

  private:
    /// Adds the number, and the body if there is one, and sends the message.
    void send(nlohmann::json message, nlohmann::json body);

    std::mutex _mutex;     ///< Guards the others, so that the numbers are sent in their order.
    std::ostream* _output; ///< Never null.
    int _lastSeq = 0;
};

} // namespace endo::dap
