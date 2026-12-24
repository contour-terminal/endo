// SPDX-License-Identifier: Apache-2.0
#include <shell/agent/LineRunner.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <format>
#include <functional>
#include <string>
#include <utility>

#include <agent/GitCommand.hpp>
#include <commands/TestServices.hpp>
#include <platform/testing/MockProcessManager.hpp>

using namespace endo;
using namespace std::chrono_literals;
using agentmode::LineRunner;

namespace
{

/// How long a line may take. On a busy machine, a debug build needs long to start.
constexpr auto Patience = 120s;

LineRunner realRunner(std::function<bool()> isCancelled = {})
{
    return { commands::testing::nativeProcesses(), ENDO_PROGRAM, std::move(isCancelled) };
}

} // namespace

TEST_CASE("LineRunner.runs_a_typed_line", "[agent]")
{
    auto const runner = realRunner();

    auto const words = runner.run("echo one 'two three'", Patience);
    CHECK(words.output == "one two three\n");
    CHECK(words.exitCode == 0);
    CHECK_FALSE(words.timedOut);

    // The language, not only commands.
    CHECK(runner.run("let x = 20\nx + 1", Patience).output.contains("21"));

    // What it writes as an error counts, too, and its exit code is that of the line.
    auto const failed = runner.run("no-such-program-here", Patience);
    CHECK(failed.output.contains("no-such-program-here"));
    CHECK(failed.exitCode != 0);
    CHECK(runner.run("exit 7", Patience).exitCode == 7);
}

TEST_CASE("LineRunner.has_no_input", "[agent]")
{
    // It would wait for ever on a terminal.
    auto const result = realRunner().run("cat", Patience);
    CHECK(result.output.empty());
    CHECK(result.exitCode == 0);
}

TEST_CASE("LineRunner.each_line_has_its_own_shell", "[agent]")
{
    auto const runner = realRunner();
    CHECK(runner.run("let secret = 5; cd /", Patience).exitCode == 0);
    CHECK(runner.run("secret", Patience).exitCode != 0);
    CHECK(runner.run("pwd", Patience).output != "/\n");
}

TEST_CASE("LineRunner.ends_what_takes_too_long", "[agent]")
{
    auto const start = std::chrono::steady_clock::now();
    auto const result = realRunner().run("sleep 1000", 1s);
    CHECK(result.timedOut);
    CHECK(result.exitCode != 0);
    CHECK(std::chrono::steady_clock::now() - start < Patience);
}

TEST_CASE("LineRunner.ends_what_is_cancelled", "[agent]")
{
    auto questions = std::atomic { 0 };
    auto const result = realRunner([&] { return ++questions > 5; }).run("sleep 1000", 1h);
    CHECK_FALSE(result.timedOut);
    CHECK(result.exitCode != 0);
    CHECK(result.output.contains("cancelled by the user"));
}

TEST_CASE("LineRunner.keeps_a_limited_output", "[agent]")
{
    auto const result = realRunner().run("seq 1 400000", Patience);
    CHECK(result.exitCode == 0);
    CHECK(result.output.starts_with("1\n2\n"));
    CHECK(result.output.size() == 1024 * 1024);
}

TEST_CASE("LineRunner.refuses_what_is_no_line", "[agent]")
{
    // `endo -c ""` would be a shell that reads its input, and a null character would hide the rest.
    auto processes = platform::testing::MockProcessManager {};
    auto const runner = LineRunner { processes, "endo", {} };
    CHECK(runner.run("", 1s).exitCode == 126);
    CHECK(runner.run(" \n", 1s).exitCode == 126);
    CHECK(runner.run(std::string { "echo a\0; rm b", 13 }, 1s).exitCode == 126);
    CHECK(processes.spawnedConfigs().empty());
}

TEST_CASE("LineRunner.git_arguments_arrive_as_they_are", "[agent]")
{
    // The language of the shell must read each word that GitTool writes as the word that was asked about.
    auto const runner = realRunner();
    for (auto const* const word: { "plain",       "two words", "it's",
                                   "a\"b",        "$(echo x)", "$HOME",
                                   "`echo x`",    "; echo x",  "a && b",
                                   "*",           "{a,b}",     "~",
                                   "back\\slash", "\\n",       "#x",
                                   "//x",         "...x",      "-x",
                                   "ä€",          "",          "subject\n\n# body `x`\n; echo y\t",
                                   "\x1b[2K\x01" })
    {
        INFO("word: " << word);
        auto const line = std::format("printf '[%s]' {}", agent::quotedWord(word));
        CHECK(runner.run(line, Patience).output == std::format("[{}]", word));
    }
}

TEST_CASE("LineRunner.definitions_end_with_their_line", "[agent]")
{
    // CommandNames relies on it: a name means the same in each new line, whatever ran before.
    auto const runner = realRunner();
    CHECK(runner.run("let pwd () = print \"hidden\"\npwd", Patience).output.contains("hidden"));
    CHECK_FALSE(runner.run("pwd", Patience).output.contains("hidden"));
}
