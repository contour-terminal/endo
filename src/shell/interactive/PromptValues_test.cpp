// SPDX-License-Identifier: Apache-2.0
#include <shell/interactive/TestPrompt.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <ctime>
#include <optional>
#include <string>
#include <vector>

/// What a bare value shows.

using namespace endo::interactive::testing;

TEST_CASE("prompt.values")
{
    checkRows(std::vector<PromptRow> {
        { .name = "shell.bare_expr.number", .lines = { "42" }, .output = "42\n" },
        { .name = "shell.bare_expr.arithmetic", .lines = { "(3 + 4)" }, .output = "7\n" },
        { .name = "shell.bare_expr.list", .lines = { "([1; 2; 3])" }, .output = "[1; 2; 3]\n" },
        // Unlike today, a list needs no parentheses.
        { .name = "shell.bare_expr.list", .lines = { "[1; 2; 3]" }, .output = "[1; 2; 3]\n" },
        { .name = "shell.bare_expr.option_some", .lines = { "Some 42" }, .output = "Some 42\n" },
        { .name = "shell.bare_expr.option_none", .lines = { "None" }, .output = "None\n" },
        { .name = "shell.bare_expr.tuple", .lines = { "(1, 2)" }, .output = "(1, 2)\n" },
        { .name = "shell.bare_expr.function_call",
          .lines = { "let add x y = x + y", "add 3 4" },
          .output = "7\n" },
        { .name = "shell.bare_expr.string_quoted",
          .lines = { R"(let greet () = "hello")", "greet ()" },
          .output = "\"hello\"\n" },
        { .name = "shell.bare_expr.match",
          .lines = { "match Some 42 with | Some x -> x | None -> 0" },
          .output = "42\n" },
        { .name = "shell.bare_expr.if_then_else", .lines = { "if true then 10 else 20" }, .output = "10\n" },
        { .name = "shell.bare_expr.rand", .lines = { "rand 5 5" }, .output = "5\n" },
        { .name = "shell.bare_expr.paren_string_pipeline_display",
          .lines = { R"(("hello\nworld") |> lines)" },
          .output = "[\"hello\"; \"world\"]\n" },
    });
}

TEST_CASE("prompt.values.unit_is_not_shown")
{
    checkRows(std::vector<PromptRow> {
        { .name = "shell.bare_expr.unit_suppressed", .lines = { R"(print "hello")" }, .output = "hello" },
        { .name = "shell.bare_expr.println_unit_suppressed",
          .lines = { R"(println "hello")" },
          .output = "hello\n" },
        { .name = "shell.bare_expr.println_pipeline_unit_suppressed",
          .lines = { R"(3 |> fun n -> println $"count: {n}")" },
          .output = "count: 3\n" },
        { .name = "shell.bare_expr.unit_function_no_display",
          .lines = { R"(let setup () = print "configured")", "setup ()" },
          .output = "configured" },
        { .name = "shell.bare_expr.paren_string_pipeline_each",
          .lines = { R"(("hello\nworld") |> lines |> each println)" },
          .output = "hello\nworld\n" },
        { .name = "shell.shell_command_expr.capture_in_pipeline",
          .lines = { "(& echo hello)? |> lines |> length |> print" },
          .output = "1" },
        { .name = "shell.fsharp.pipeline_map_take_each_println",
          .lines = { "([1; 2; 3]) |> map (fun x -> (x, x * 2)) |> take 2 |> each println" },
          .output = "(1, 2)\n(2, 4)\n" },
    });
}

TEST_CASE("prompt.values.fields_of_processes")
{
    // shell.fsharp.structured_pipeline_map_tuple_fields
    auto prompt = TestPrompt {};
    CHECK(prompt("ps |> map (_.cpu, _.command) |> take 1 |> each println").exitCode == 0);
    auto const output = prompt.output();
    CHECK(output.starts_with('('));
    CHECK(output.contains('.'));
    CHECK(output.ends_with(")\n"));
}

#if !defined(_WIN32)

TEST_CASE("prompt.values.times_are_local")
{
    // A zone that is half an hour off, and has a time for summer and one for winter.
    auto const* const before = std::getenv("TZ");
    auto const restore =
        std::optional<std::string> { before != nullptr ? std::optional<std::string> { before }
                                                       : std::nullopt };
    REQUIRE(::setenv("TZ", "America/St_Johns", 1) == 0);
    ::tzset();
    {
        auto prompt = TestPrompt {};
        // 2024-07-15 and 2024-01-15, each at 12:00 in UTC.
        CHECK(prompt("DateTime.fromEpoch 1721044800").take() == "2024-07-15 09:30:00\n");
        CHECK(prompt("DateTime.fromEpoch 1705320000").take() == "2024-01-15 08:30:00\n");
        CHECK(prompt("[DateTime.fromEpoch 1705320000]").take() == "[2024-01-15 08:30:00]\n");
        CHECK(prompt("[(1, DateTime.fromEpoch 1721044800)]").take().contains("2024-07-15 09:30:00"));

        // What a program computes with, and what it writes, stays as it is.
        CHECK(prompt("println (DateTime.fromEpoch 1721044800)").take() == "2024-07-15 12:00:00\n");
        CHECK(prompt(R"(println $"{DateTime.fromEpoch 1721044800}")").take() == "2024-07-15 12:00:00\n");
        CHECK(prompt("(DateTime.fromEpoch 1721044800).hour").take() == "12\n");
    }
    if (restore)
        ::setenv("TZ", restore->c_str(), 1);
    else
        ::unsetenv("TZ");
    ::tzset();
}

#endif
