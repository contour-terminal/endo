// SPDX-License-Identifier: Apache-2.0
#include <shell/interactive/TestPrompt.hpp>

#include <catch2/catch_test_macros.hpp>

#include <vector>

/// What the words of a command become.

using namespace endo::interactive::testing;

TEST_CASE("prompt.words.variables")
{
    checkRows(std::vector<PromptRow> {
        { .name = "shell.variable.simple_substitution",
          .lines = { "export GREETING=hello", "echo $GREETING" },
          .output = "hello\n" },
    });
}

TEST_CASE("prompt.words.substitution")
{
    checkRows(std::vector<PromptRow> {
        { .name = "shell.subst.command_multiple_words",
          .lines = { "echo $(echo hello world)" },
          .output = "hello world\n" },
    });
}
