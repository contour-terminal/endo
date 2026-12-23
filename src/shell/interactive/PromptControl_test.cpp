// SPDX-License-Identifier: Apache-2.0
#include <shell/interactive/TestPrompt.hpp>

#include <catch2/catch_test_macros.hpp>

#include <csignal>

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
        // Both have the same rank, from left to right.
        { .name = "shell.logical.mixed_operators",
          .lines = { "true && false || echo hello" },
          .output = "hello\n" },
        { .name = "shell.variable.exit_status", .lines = { "exit 42", "echo $?" }, .output = "42\n" },
    });
}

#if !defined(_WIN32)

TEST_CASE("prompt.how_a_program_ended")
{
    // shell.outcome.signal_recorded
    auto prompt = TestPrompt {};
    auto const& outcome = prompt("sh -c 'kill -SEGV $$'").last.outcome;
    CHECK(outcome.status == 128 + SIGSEGV);
    CHECK(outcome.signal == SIGSEGV);
    CHECK_FALSE(outcome.stopped);
}

#endif
