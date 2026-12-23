// SPDX-License-Identifier: Apache-2.0
#include <shell/interactive/TestPrompt.hpp>

#include <catch2/catch_test_macros.hpp>

#include <vector>

/// What a bare value shows.

using namespace endo::interactive::testing;

TEST_CASE("prompt.values")
{
    checkRows(std::vector<PromptRow> {
        { .name = "shell.bare_expr.string_quoted",
          .lines = { "let greet () = \"hello\"", "greet ()" },
          .output = "\"hello\"\n" },
    });
}
