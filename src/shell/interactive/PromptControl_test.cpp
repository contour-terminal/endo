// SPDX-License-Identifier: Apache-2.0
#include <shell/interactive/TestPrompt.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <csignal>
#include <filesystem>
#include <format>
#include <thread>
#include <vector>

/// Exit codes, and what decides whether a part of a line runs.

using namespace endo::interactive::testing;

TEST_CASE("prompt.exit")
{
    // shell.syntax.exit
    auto prompt = TestPrompt {};
    CHECK(prompt("exit").last.shellExit == 0);
    CHECK(prompt("exit 1").last.shellExit == 1);
    CHECK(prompt("exit 123").last.shellExit == 123);
    // Without a number, it is the exit code of the last part.
    CHECK(prompt("false; exit").last.shellExit == 1);
    // shell.fsharp.match_bool_false, shell.fsharp.match_nested_in_let
    CHECK(prompt("let r = match false with | true -> 1 | false -> 2; exit (r)").last.shellExit == 2);
    CHECK(prompt("let x = 7; let y = match x with | 0 -> 0 | n -> n * 2; exit (y)").last.shellExit == 14);
}

TEST_CASE("prompt.control")
{
    checkRows(std::vector<PromptRow> {
        // Line breaks divide as `;` does.
        { .name = "shell.syntax.multiline", .lines = { "echo a\necho b\necho c" }, .output = "a\nb\nc\n" },
        { .name = "shell.logical.and_success", .lines = { "true && echo hello" }, .output = "hello\n" },
        { .name = "shell.logical.and_failure",
          .lines = { "false && echo hello" },
          .output = "",
          .exitCode = 1 },
        { .name = "shell.logical.or_success", .lines = { "true || echo hello" }, .output = "" },
        { .name = "shell.logical.or_failure", .lines = { "false || echo hello" }, .output = "hello\n" },
        { .name = "shell.logical.chained_and",
          .lines = { "true && true && echo hello" },
          .output = "hello\n" },
        // Also shell.logical.chained_or_real_commands.
        { .name = "shell.logical.chained_or",
          .lines = { "false || false || echo hello" },
          .output = "hello\n" },
        { .name = "shell.logical.chained_and_real_commands",
          .lines = { "echo a && echo b && echo c" },
          .output = "a\nb\nc\n" },
        { .name = "shell.logical.chained_and_first_fails",
          .lines = { "false && echo b && echo c" },
          .output = "",
          .exitCode = 1 },
        { .name = "shell.logical.chained_and_middle_fails",
          .lines = { "echo a && false && echo c" },
          .output = "a\n",
          .exitCode = 1 },
        // Both have the same rank, from left to right.
        { .name = "shell.logical.mixed_operators",
          .lines = { "true && false || echo hello" },
          .output = "hello\n" },
        { .name = "shell.logical.exit_code_propagation_and",
          .lines = { "true && false", "echo $?" },
          .output = "1\n" },
        { .name = "shell.logical.exit_code_propagation_or",
          .lines = { "false || true", "echo $?" },
          .output = "0\n" },
        { .name = "shell.logical.with_pipeline",
          .lines = { "echo hello | cat && echo world" },
          .output = "hello\nworld\n" },
    });
}

TEST_CASE("prompt.interrupted_line")
{
    auto prompt = TestPrompt {};
    std::ignore = prompt("true");
    prompt.session->interruptLine();
    CHECK(prompt.session->look().lastExitCode == 130);
    CHECK(prompt("echo $?").output() == "130\n");
}

TEST_CASE("prompt.exit_code")
{
    checkRows(std::vector<PromptRow> {
        { .name = "shell.variable.exit_status", .lines = { "exit 42", "echo $?" }, .output = "42\n" },
        { .name = "shell.variable.braced_exit_status",
          .lines = { "exit 99", "echo ${?}" },
          .output = "99\n" },
        { .name = "shell.variable.exit_status_after_success",
          .lines = { "true", "echo $?" },
          .output = "0\n" },
        { .name = "shell.variable.exit_status_after_failure",
          .lines = { "false", "echo $?" },
          .output = "1\n" },
        // Without any command, the old code does not stay.
        { .name = "shell.exit_code.of_the_same_failure_twice",
          .lines = { "exit 3", "let x = 1", "echo $?" },
          .output = "0\n" },
    });
}

#if !defined(_WIN32)

TEST_CASE("prompt.how_a_program_ended")
{
    auto prompt = TestPrompt {};
    // shell.exit_code.of_the_same_failure_twice
    CHECK(prompt("sh -c 'exit 3'").exitCode == 3);
    CHECK(prompt("sh -c 'exit 3'").exitCode == 3);
    {
        // shell.outcome.signal_recorded.
        auto const& outcome = prompt("sh -c 'kill -SEGV $$'").last.outcome;
        CHECK(outcome.status == 128 + SIGSEGV);
        CHECK(outcome.signal == SIGSEGV);
        CHECK_FALSE(outcome.stopped);
    }
    {
        // shell.outcome.exit_139_is_not_a_crash
        auto const& outcome = prompt("sh -c 'exit 139'").last.outcome;
        CHECK(outcome.status == 139);
        CHECK_FALSE(outcome.signal.has_value());
    }
    {
        // shell.outcome.later_status_wins, shell.outcome.reset_forgets_the_wait
        auto const& outcome = prompt("sh -c 'kill -SEGV $$'; cd .").last.outcome;
        CHECK(outcome.status == 0);
        CHECK_FALSE(outcome.signal.has_value());
    }
}

#endif

TEST_CASE("prompt.jobs_hear_of_a_terminal_that_is_gone")
{
    // The end of the terminal's input can be the only news of it. That is no reason to leave jobs behind.
    auto prompt = TestPrompt {};
    if (!endo::engine::heedsHangUp())
        SKIP("whoever runs this ignores SIGHUP");
    auto const ready = prompt.home / "ready";
    auto const news = prompt.home / "news";
    auto const program =
        prompt.write("job.sh",
                     std::format("trap 'echo > \"{}\"; exit' HUP\necho > \"{}\"\n"
                                 // It ends by itself too, if nobody tells it.
                                 "i=0; while [ $i -lt 600 ]; do i=$((i + 1)); sleep 0.1; done\n",
                                 news.generic_string(),
                                 ready.generic_string()));
    auto const waitFor = [](std::filesystem::path const& file) {
        auto const end = std::chrono::steady_clock::now() + std::chrono::seconds { 60 };
        while (!std::filesystem::exists(file) && std::chrono::steady_clock::now() < end)
            std::this_thread::sleep_for(std::chrono::milliseconds { 10 });
        return std::filesystem::exists(file);
    };
    prompt(std::format("sh '{}' &", program.generic_string()));
    CAPTURE(prompt.output());
    REQUIRE(waitFor(ready));
    prompt.session->end(endo::interactive::TerminalState::Gone);
    CHECK(waitFor(news));
}
