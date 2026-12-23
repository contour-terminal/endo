// SPDX-License-Identifier: Apache-2.0
#include <http/HttpClient.hpp>
#include <http/LocalTcpListener.hpp>

#include <catch2/catch_test_macros.hpp>

#include <expected>
#include <format>
#include <future>
#include <string>
#include <string_view>

#include <runtime/natives/RequestServer.hpp>

using namespace endo::runtime;

TEST_CASE("natives.RequestServer")
{
    // A port that was free a moment ago.
    auto const port = [] {
        auto listener = endo::http::LocalTcpListener {};
        return listener.start().value();
    }();
    auto server = natives::NetRequestServer {};
    auto client = std::future<std::string> {};
    auto requested = std::string {};
    auto const handler = [&](std::string_view path) -> std::optional<std::string> {
        requested = path;
        return "body";
    };
    // The first question comes once the port is open, and the server ends once the client has its answer.
    auto const stop = [&] {
        if (!client.valid())
            client = std::async(std::launch::async, [port] {
                auto const http = endo::http::HttpClient {};
                auto const response = http.get(std::format("http://127.0.0.1:{}/a?b", port));
                return response ? response->body : response.error().message;
            });
        return client.wait_for(std::chrono::seconds { 0 }) == std::future_status::ready;
    };
    CHECK(server.serve(port, handler, stop));
    CHECK(client.get() == "body");
    CHECK(requested == "/a?b");

    // A handler that fails ends the server without a press of Ctrl-C.
    auto status = std::future<int64_t> {};
    auto const goOn = [&] {
        if (!status.valid())
            status = std::async(std::launch::async, [port] {
                auto const response =
                    endo::http::HttpClient {}.get(std::format("http://127.0.0.1:{}/", port));
                return response ? int64_t { response->statusCode } : int64_t { 0 };
            });
        return false;
    };
    CHECK(server.serve(port, [](std::string_view) { return std::nullopt; }, goOn));
    CHECK(status.get() == 500);

    auto occupied = endo::http::LocalTcpListener {};
    auto const taken = occupied.start();
    REQUIRE(taken);
    CHECK_FALSE(server.serve(*taken, handler, stop));
}
