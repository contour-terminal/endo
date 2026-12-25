// SPDX-License-Identifier: Apache-2.0
#include <http/HttpClient.hpp>

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <future>
#include <string>

#include <runtime/natives/Connections.hpp>

using namespace endo::runtime;

namespace
{
/// Never wants to stop.
bool goOn()
{
    return false;
}

/// @return What a client gets for a path, or why it gets nothing.
std::string get(uint16_t port, std::string const& path)
{
    auto const response = endo::http::HttpClient {}.get(std::format("http://127.0.0.1:{}{}", port, path));
    return response ? response->body : "error";
}
} // namespace

TEST_CASE("natives.Connections.each_client_gets_its_answer")
{
    auto connections = natives::NetConnections {};
    auto const server = connections.listen(0);
    REQUIRE(server.has_value());
    auto const port = connections.port(*server);
    auto first = std::async(std::launch::async, [&] { return get(port, "/first"); });
    auto const one = connections.next(*server, goOn);
    REQUIRE(one.has_value());
    auto second = std::async(std::launch::async, [&] { return get(port, "/second"); });
    auto const two = connections.next(*server, goOn);
    REQUIRE(two.has_value());
    CHECK(connections.count() == 2);
    // The one that came last can be answered first.
    CHECK(connections.path(*two, goOn) == "/second");
    CHECK(connections.answer(*two, "2", goOn).has_value());
    connections.close(*two);
    CHECK(second.get() == "2");
    // Without a question for the path.
    CHECK(connections.answer(*one, "1", goOn).has_value());
    connections.close(*one);
    CHECK(first.get() == "1");
    CHECK(connections.count() == 0);
    connections.closeServer(*server);
}

TEST_CASE("natives.Connections.the_wait_for_a_client_can_be_stopped")
{
    auto connections = natives::NetConnections {};
    auto const server = connections.listen(0);
    REQUIRE(server.has_value());
    auto questions = 0;
    auto const soon = [&] {
        return ++questions > 2;
    };
    CHECK_FALSE(connections.next(*server, soon).has_value());
    // Nobody else can have the port meanwhile.
    CHECK_FALSE(connections.listen(connections.port(*server)).has_value());
}
