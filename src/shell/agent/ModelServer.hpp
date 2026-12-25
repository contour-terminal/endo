// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <sys/socket.h>

#include <unistd.h>

#include <netinet/in.h>
#include <nlohmann/json.hpp>
#include <platform/Streams.hpp>

/// @file ModelServer.hpp
/// A provider of models for tests of the program endo, on POSIX.

namespace endo::agentmode::testing
{

/// Speaks as much of the protocol of OpenAI as endo needs, on this computer only, and gives the answers of a
/// test in their order.
class ModelServer
{
  public:
    /// @param answers What the model says: each the `delta` of a message.
    explicit ModelServer(std::vector<nlohmann::json> answers):
        _answers(std::move(answers)), _listener { socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0) }
    {
        REQUIRE(_listener >= 0);
        auto address = sockaddr_in {};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        auto length = socklen_t { sizeof(address) };
        REQUIRE(bind(_listener, reinterpret_cast<sockaddr*>(&address), length) == 0);
        REQUIRE(listen(_listener, 8) == 0);
        REQUIRE(getsockname(_listener, reinterpret_cast<sockaddr*>(&address), &length) == 0);
        _port = ntohs(address.sin_port);
        _thread = std::jthread { [this](std::stop_token const& stop) { serve(stop); } };
    }

    ~ModelServer()
    {
        _thread.request_stop();
        _thread.join();
        close(_listener);
    }

    ModelServer(ModelServer const&) = delete;
    ModelServer(ModelServer&&) = delete;
    ModelServer& operator=(ModelServer const&) = delete;
    ModelServer& operator=(ModelServer&&) = delete;

    /// @return An answer that ends the turn.
    [[nodiscard]] static nlohmann::json says(std::string_view text) { return { { "content", text } }; }

    /// @return An answer that wants to run a line.
    [[nodiscard]] static nlohmann::json runs(std::string_view line)
    {
        // Lists are written as such: `{ { … } }` around one element would be that element.
        auto const function =
            nlohmann::json { { "name", "shell_execute" },
                             { "arguments", nlohmann::json { { "command", line } }.dump() } };
        return { { "tool_calls",
                   nlohmann::json::array(
                       { nlohmann::json { { "index", 0 }, { "id", "call" }, { "function", function } } }) } };
    }

    /// @return Where it listens, for the settings.
    [[nodiscard]] std::string url() const { return std::format("http://127.0.0.1:{}/v1", _port); }

    /// @return What it was sent.
    [[nodiscard]] std::vector<std::string> requests() const
    {
        auto const lock = std::scoped_lock { _mutex };
        return _requests;
    }

  private:
    void serve(std::stop_token const& stop)
    {
        while (!stop.stop_requested())
        {
            if (platform::waitForInput(_listener, std::chrono::milliseconds { 50 })
                != platform::InputState::Ready)
                continue;
            auto const connection = accept(_listener, nullptr, nullptr);
            if (connection < 0)
                continue;
            answer(connection);
            close(connection);
        }
    }

    void answer(int connection)
    {
        auto request = std::string {};
        auto buffer = std::array<char, 4096> {};
        while (!isComplete(request))
        {
            auto const count = read(connection, buffer.data(), buffer.size());
            if (count <= 0)
                return;
            request.append(buffer.data(), static_cast<std::size_t>(count));
        }
        auto const lock = std::scoped_lock { _mutex };
        _requests.push_back(std::move(request));
        auto const index = _requests.size() - 1;
        auto const delta = index < _answers.size() ? _answers[index] : says("(the script has ended)");
        auto const choice =
            nlohmann::json { { "delta", delta },
                             { "finish_reason", delta.contains("tool_calls") ? "tool_calls" : "stop" } };
        auto const chunk = nlohmann::json { { "choices", nlohmann::json::array({ choice }) } };
        std::ignore = platform::writeAll(connection,
                                         std::format("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                                                     "Connection: close\r\n\r\ndata: {}\n\ndata: [DONE]\n\n",
                                                     chunk.dump()));
    }

    /// @return Whether a request has all of its body.
    [[nodiscard]] static bool isComplete(std::string const& request)
    {
        auto const end = request.find("\r\n\r\n");
        if (end == std::string::npos)
            return false;
        constexpr auto Name = std::string_view { "Content-Length: " };
        auto const length = request.find(Name);
        return length == std::string::npos || length > end
               || request.size() >= end + 4 + std::stoul(request.substr(length + Name.size()));
    }

    std::vector<nlohmann::json> _answers;
    int _listener;
    std::uint16_t _port = 0;
    mutable std::mutex _mutex;
    std::vector<std::string> _requests;
    std::jthread _thread;
};

} // namespace endo::agentmode::testing
