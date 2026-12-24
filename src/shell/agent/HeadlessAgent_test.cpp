// SPDX-License-Identifier: Apache-2.0
#include <shell/agent/HeadlessAgent.hpp>
#include <shell/agent/LineRunner.hpp>
#include <shell/agent/ScriptedProvider.hpp>

#include <http/HttpClient.hpp>

#include <core/platform/PathUtils.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <agent/GitCommand.hpp>
#include <commands/TestServices.hpp>

using namespace endo;
using agentmode::testing::ScriptedProvider;

namespace
{

/// What a run has left behind.
struct Ran
{
    agent::HeadlessRunResult result;
    std::vector<std::string> lines; ///< The lines that ran.
    std::string out;
    std::string err;
};

/// Runs an agent whose lines do not run, but are noted.
/// @param answers What the model says.
/// @param options How to run it.
Ran run(std::vector<agent::GenerateResult> answers, agent::AgentRunOptions const& options)
{
    auto provider = ScriptedProvider { std::move(answers) };
    auto const client = http::HttpClient {};
    auto const config = agent::AgentConfig {};
    auto const context = agentmode::AgentContext {};
    auto lines = std::vector<std::string> {};
    auto out = std::ostringstream {};
    auto err = std::ostringstream {};
    auto result = agentmode::runHeadlessAgent(
        options,
        { .provider = provider,
          .httpClient = client,
          .config = config,
          .context = context,
          .runLine =
              [&](std::string const& line, std::chrono::milliseconds) {
                  lines.push_back(line);
                  return agent::ShellExecResult { .output = "ran", .exitCode = 0, .timedOut = false };
              },
          .place = { .meaningOf = [](std::string_view) { return agent::NameMeaning::Command; },
                     .project = agent::ProjectFolder { "/nowhere/home/project", "/nowhere/home" } },
          .out = out,
          .err = err });
    return { .result = std::move(result), .lines = std::move(lines), .out = out.str(), .err = err.str() };
}

} // namespace

TEST_CASE("HeadlessAgent.answers", "[agent]")
{
    auto const ran = run({ ScriptedProvider::says("Hello \x1b[2Jthere") }, { .prompt = "hi" });
    CHECK(ran.result.success);
    CHECK(ran.out == "Hello [2Jthere\n");
    CHECK(ran.err.contains("scripted/none"));
}

TEST_CASE("HeadlessAgent.runs_what_only_reads", "[agent]")
{
    auto const ran =
        run({ ScriptedProvider::runs("ls -l"), ScriptedProvider::says("done") }, { .prompt = "look" });
    CHECK(ran.lines == std::vector<std::string> { "ls -l" });
    CHECK(ran.out == "done\n");
}

TEST_CASE("HeadlessAgent.refuses_what_needs_a_question", "[agent]")
{
    for (auto const* const line: { "touch x",
                                   "rm x",
                                   "ls > x",
                                   "echo $(rm x)",
                                   "no-such-program",
                                   "ls; rm x",
                                   "env rm x",
                                   "find . -delete",
                                   "cat /etc/passwd",
                                   "cat ~/.ssh/id_ed25519",
                                   "head ../other/file",
                                   "grep -r x /etc",
                                   "cp x .git/config" })
    {
        INFO("line: " << line);
        auto const ran =
            run({ ScriptedProvider::runs(line), ScriptedProvider::says("sorry") }, { .prompt = "do it" });
        CHECK(ran.lines.empty());
        CHECK(ran.err.contains("refused without --auto-approve"));
        CHECK(ran.err.contains(line));
        CHECK(ran.result.success);
        REQUIRE(ran.result.toolCalls.size() == 1);
        CHECK(ran.result.toolCalls.front().isError);
    }

    auto const folder = core::testing::ScopedTempDir { "endo-headless" };
    auto const file = folder.path() / "written";
    auto const ran =
        run({ ScriptedProvider::uses("write_file",
                                     { { "path", core::platform::normalizePath(file) }, { "content", "x" } }),
              ScriptedProvider::uses("endo_execute", { { "source", "1 + 1" } }),
              ScriptedProvider::uses("git", { { "subcommand", "push" } }),
              ScriptedProvider::uses("web_fetch", { { "url", "https://example.invalid/?q=secret" } }),
              ScriptedProvider::uses("read_file", { { "path", "/etc/passwd" } }),
              ScriptedProvider::uses("list_directory", { { "path", "/etc" } }),
              ScriptedProvider::says("sorry") },
            { .prompt = "do it" });
    CHECK_FALSE(std::filesystem::exists(file));
    CHECK(ran.lines.empty());
    CHECK(ran.result.toolCalls.size() == 6);
    CHECK(std::ranges::all_of(ran.result.toolCalls, [](auto const& call) { return call.isError; }));
    CHECK(ran.err.contains("https://example.invalid/?q=secret"));
    CHECK(ran.err.contains("/etc/passwd"));
}

TEST_CASE("HeadlessAgent.auto_approve", "[agent]")
{
    auto const ran = run({ ScriptedProvider::runs("touch x"),
                           ScriptedProvider::runs("vim x"),
                           ScriptedProvider::says("done") },
                         { .prompt = "do it", .autoApprove = true });
    // What is blocked stays so.
    CHECK(ran.lines == std::vector<std::string> { "touch x" });
}

TEST_CASE("HeadlessAgent.json", "[agent]")
{
    auto const ran =
        run({ ScriptedProvider::runs("rm x"), ScriptedProvider::runs("ls"), ScriptedProvider::says("done") },
            { .prompt = "do it", .jsonOutput = true });
    auto const json = nlohmann::json::parse(ran.out);
    CHECK(json["success"] == true);
    CHECK(json["response"] == "done");
    REQUIRE(json["tool_calls"].size() == 2);
    CHECK(json["tool_calls"][0]["arguments"]["command"] == "rm x");
    CHECK(json["tool_calls"][0]["is_error"] == true);
    CHECK(json["tool_calls"][1]["arguments"]["command"] == "ls");
    CHECK(json["tool_calls"][1]["is_error"] == false);
}

TEST_CASE("HeadlessAgent.reports_errors", "[agent]")
{
    auto const ran = run({}, { .prompt = "hi" });
    CHECK_FALSE(ran.result.success);
    CHECK(ran.err.contains("the script has no more answers"));
}

TEST_CASE("HeadlessAgent.with_the_real_shell", "[agent]")
{
    auto const folder = core::testing::ScopedTempDir { "endo-headless-real" };
    auto const kept = folder.path() / "kept";
    auto const made = folder.path() / "made";
    std::filesystem::create_directory(kept);
    auto const nameOf = [](std::filesystem::path const& path) {
        return agent::quotedWord(core::platform::normalizePath(path));
    };

    auto const client = http::HttpClient {};
    auto const config = agent::AgentConfig {};
    auto const context = agentmode::AgentContext {};
    auto const runner =
        agentmode::LineRunner { commands::testing::nativeProcesses(), ENDO_PROGRAM, [] { return false; } };
    auto const runReal = [&](std::string line, agent::AgentRunOptions const& options) {
        auto provider =
            ScriptedProvider { { ScriptedProvider::runs(std::move(line)), ScriptedProvider::says("done") } };
        auto out = std::ostringstream {};
        auto err = std::ostringstream {};
        return agentmode::runHeadlessAgent(
            options,
            { .provider = provider,
              .httpClient = client,
              .config = config,
              .context = context,
              .runLine = std::bind_front(&agentmode::LineRunner::run, &runner),
              .place = { .meaningOf = [](std::string_view) { return agent::NameMeaning::Command; },
                         .project = agent::ProjectFolder { "/nowhere/home/project", "/nowhere/home" } },
              .out = out,
              .err = err });
    };

    std::ignore = runReal("rm -r " + nameOf(kept), { .prompt = "remove it" });
    CHECK(std::filesystem::exists(kept));
    std::ignore = runReal("mkdir " + nameOf(made), { .prompt = "make it", .autoApprove = true });
    CHECK(std::filesystem::exists(made));
}
