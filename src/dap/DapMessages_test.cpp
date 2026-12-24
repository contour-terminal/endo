// SPDX-License-Identifier: Apache-2.0
#include <editor-protocol/TestHelpers.hpp>

#include <catch2/catch_test_macros.hpp>

#include <ranges>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <dap/DapChannel.hpp>
#include <dap/DapTypes.hpp>

using namespace endo::dap;
using nlohmann::json;

namespace
{

/// @return The messages that were sent.
[[nodiscard]] std::vector<json> sentTo(std::ostringstream const& output)
{
    auto stream = std::istringstream { output.str() };
    return endo::editor_protocol::readAllMessages(stream);
}

} // namespace

TEST_CASE("DapChannel.messages", "[dap]")
{
    auto output = std::ostringstream {};
    auto channel = DapChannel { output };
    channel.respond({ .seq = 7, .command = "threads" }, { { "threads", json::array() } });
    channel.respond({ .seq = 8, .command = "pause" });
    channel.refuse({ .seq = 9, .command = "evaluate" }, "not {yet}");
    channel.announce("initialized");
    channel.announce("output", { { "output", "a\xFF" } });

    auto const messages = sentTo(output);
    REQUIRE(messages.size() == 5);
    CHECK(messages[0]
          == json { { "seq", 1 },
                    { "type", "response" },
                    { "request_seq", 7 },
                    { "command", "threads" },
                    { "success", true },
                    { "body", { { "threads", json::array() } } } });
    CHECK_FALSE(messages[1].contains("body"));
    CHECK(messages[2].at("success") == false);
    CHECK(messages[2].at("message") == "not {yet}");
    // A client would take braces in the format for the names of variables.
    auto const& error = messages[2].at("body").at("error");
    CHECK(error.at("format") == "{reason}");
    CHECK(error.at("variables").at("reason") == "not {yet}");
    CHECK(messages[3] == json { { "seq", 4 }, { "type", "event" }, { "event", "initialized" } });
    CHECK(messages[4].at("body").at("output") == "a\uFFFD");
}

TEST_CASE("DapChannel.several_threads", "[dap]")
{
    constexpr auto Each = 200;
    auto output = std::ostringstream {};
    auto channel = DapChannel { output };
    auto const announceMany = [&] {
        for ([[maybe_unused]] auto const number: std::views::iota(0, Each))
            channel.announce("output", { { "output", "text" } });
    };
    auto other = std::thread { announceMany };
    announceMany();
    other.join();

    auto const messages = sentTo(output);
    REQUIRE(messages.size() == 2 * Each);
    for (auto const& [index, message]: std::views::enumerate(messages))
        CHECK(message.at("seq") == index + 1);
}

TEST_CASE("DapChannel.the_answer_comes_first", "[dap]")
{
    auto output = std::ostringstream {};
    auto channel = DapChannel { output };
    channel.answerFirst([&] {
        // As the program does, on its own thread.
        std::thread { [&] { channel.announce("stopped"); } }.join();
        channel.respond({ .seq = 1, .command = "continue" });
    });
    CHECK_THROWS(channel.answerFirst([&] {
        channel.announce("output");
        throw std::runtime_error { "wrong" };
    }));
    channel.announce("terminated");

    auto const messages = sentTo(output);
    REQUIRE(messages.size() == 4);
    CHECK(messages[0].at("type") == "response");
    CHECK(messages[1].at("event") == "stopped");
    CHECK(messages[2].at("event") == "output");
    CHECK(messages[3].at("event") == "terminated");
    CHECK(messages[3].at("seq") == 4);
}

TEST_CASE("DapTypes.requests", "[dap]")
{
    auto const launch = json::parse(R"({ "program": "/a.endo", "args": ["b", "c"], "stopOnEntry": true,
                                         "noDebug": null, "name": "Launch", "__sessionId": 3 })")
                            .get<LaunchArguments>();
    CHECK(launch.program == "/a.endo");
    CHECK(launch.args == std::vector<std::string> { "b", "c" });
    CHECK(launch.stopOnEntry);
    CHECK_FALSE(launch.noDebug);
    CHECK_THROWS_AS(json::object().get<LaunchArguments>(), json::exception);
    CHECK_THROWS_AS((json { { "program", 5 } }.get<LaunchArguments>()), json::exception);

    auto const wanted = json::parse(R"({ "source": { "path": "/a.endo" }, "lines": [3, 5],
                                         "breakpoints": [{ "line": 3 }, { "line": 5, "condition": "x > 1" }] })")
                            .get<SetBreakpointsArguments>();
    CHECK(wanted.path == "/a.endo");
    REQUIRE(wanted.breakpoints.size() == 2);
    CHECK(wanted.breakpoints[0].line == 3);
    CHECK_FALSE(wanted.breakpoints[0].condition);
    CHECK(wanted.breakpoints[1].condition == "x > 1");

    // A text that was not saved has no path, and without breakpoints all are taken away.
    auto const none = json { { "source", { { "name", "Untitled" } } } }.get<SetBreakpointsArguments>();
    CHECK(none.path.empty());
    CHECK(none.breakpoints.empty());
}

TEST_CASE("DapTypes.answers", "[dap]")
{
    CHECK(json(Breakpoint { .id = 2, .verified = true, .line = 4, .message = {} })
          == json { { "id", 2 }, { "verified", true }, { "line", 4 } });
    CHECK(json(Breakpoint { .id = 2, .verified = false, .line = 4, .message = "no code" }).at("message")
          == "no code");
    CHECK(json(StackFrame { .id = 1, .name = "f", .path = "/b/a.endo", .line = 3, .column = 5 })
          == json { { "id", 1 },
                    { "name", "f" },
                    { "line", 3 },
                    { "column", 5 },
                    { "source", { { "name", "a.endo" }, { "path", "/b/a.endo" } } } });
    // The client shows it, but does not try to open a file.
    auto const inLibrary =
        json(StackFrame { .id = 1, .name = "List.map", .path = {}, .line = 0, .column = 0 });
    CHECK_FALSE(inLibrary.contains("source"));
    CHECK(inLibrary.at("presentationHint") == "subtle");
    CHECK(json(Scope { .name = "Locals", .variablesReference = 5, .presentationHint = "locals" })
          == json { { "name", "Locals" },
                    { "variablesReference", 5 },
                    { "expensive", false },
                    { "presentationHint", "locals" } });
    CHECK(json(Variable { .name = "x", .value = "5", .type = "i64", .variablesReference = 0 })
          == json { { "name", "x" }, { "value", "5" }, { "type", "i64" }, { "variablesReference", 0 } });
}

TEST_CASE("DapMessages.hit_counts", "[dap]")
{
    using enum endo::debugger::HitComparison;
    using Rule = endo::debugger::HitRule;
    using endo::dap::hitRuleOf;
    using endo::debugger::isMet;

    CHECK(hitRuleOf("5") == Rule { .comparison = Equal, .number = 5 });
    CHECK(hitRuleOf(" == 5 ") == Rule { .comparison = Equal, .number = 5 });
    CHECK(hitRuleOf(">=12") == Rule { .comparison = GreaterOrEqual, .number = 12 });
    CHECK(hitRuleOf("> 1") == Rule { .comparison = Greater, .number = 1 });
    CHECK(hitRuleOf("<= 1") == Rule { .comparison = LessOrEqual, .number = 1 });
    CHECK(hitRuleOf("< 1") == Rule { .comparison = Less, .number = 1 });
    CHECK(hitRuleOf("%3") == Rule { .comparison = Multiple, .number = 3 });
    for (auto const* const text: { "", " ", "often", "5 times", "-1", "%0", ">", "99999999999" })
        CHECK(!hitRuleOf(text));

    CHECK(isMet({ .comparison = Multiple, .number = 3 }, 6));
    CHECK(!isMet({ .comparison = Multiple, .number = 3 }, 7));
    CHECK(isMet({ .comparison = GreaterOrEqual, .number = 3 }, 3));
    CHECK(!isMet({ .comparison = Greater, .number = 3 }, 3));
    CHECK(!isMet({ .comparison = Less, .number = 3 }, 3));
}
