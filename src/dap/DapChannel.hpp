// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>
#include <mutex>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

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

    /// Does something whose answer has to be sent before the events that it causes on other threads: a client
    /// that hears of the next stop before the answer to `continue` takes the program for a running one. What
    /// is announced meanwhile is sent afterwards; nobody has to wait.
    /// @param act Does it and answers. Must not call this function.
    void answerFirst(std::function<void()> const& act);

  private:
    /// Adds the number and sends the message. Needs the lock.
    void send(nlohmann::json message);

    /// Sends what was held back, and from now on each event at once.
    void release();

    std::mutex _mutex;     ///< Guards the others, so that the numbers are sent in their order.
    std::ostream* _output; ///< Never null.
    int _lastSeq = 0;
    bool _isHolding = false;           ///< Whether events are held back.
    std::vector<nlohmann::json> _held; ///< Those, in their order.
};

} // namespace endo::dap
