// SPDX-License-Identifier: Apache-2.0
#include <shell/interactive/TestPrompt.hpp>

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string_view>

/// Commands that only the prompt has, or that behave differently on a terminal.

using namespace endo::interactive::testing;
using namespace std::string_view_literals;

TEST_CASE("prompt.unset")
{
    // shell.builtin.unset_refused_name_is_reported
    auto prompt = TestPrompt {};
    CHECK(prompt(R"(unset "A=B")").exitCode == 1);
    CHECK(prompt.output().contains("cannot unset 'A=B'"));
}

TEST_CASE("prompt.cat.binary_file")
{
    // shell.builtin.cat_binary_file_refuses_output
    auto prompt = TestPrompt {};
    auto const file = prompt.write("binary.dat", "hello\0world"sv);
    CHECK(prompt(std::format("cat {}", file.generic_string())).exitCode == 1);
    CHECK_FALSE(prompt.output().contains("world"));
}
