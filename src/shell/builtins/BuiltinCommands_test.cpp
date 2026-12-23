// SPDX-License-Identifier: Apache-2.0
#include <shell/Shell.hpp>
#include <shell/builtins/InlineCommandDescriptor.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/catalogue/BuiltinCommands.hpp>

using namespace endo;

namespace
{

/// Built-in commands that the shell does not run through its table of inline commands.
constexpr auto OtherCommands = std::to_array<std::string_view>({
    "bg",
    "bind",
    "cd",
    "exit",
    "export",
    "fg",
    "jobs",
    "ls",
    "ps",
    "read",
    "set",
    "unset",
    "wait",
    "which",
});

} // namespace

TEST_CASE("The strict front end knows exactly the built-in commands of the shell", "[shell][builtins]")
{
    auto expected = std::vector<std::string> { OtherCommands.begin(), OtherCommands.end() };
    for (auto const& descriptor: Shell::inlineCommandDescriptors())
        expected.emplace_back(descriptor.name);
    std::ranges::sort(expected);

    auto known = std::vector<std::string> {};
    for (auto const& command: frontend::BuiltinCommands)
        known.emplace_back(command.name);
    CHECK(known == expected);
}

TEST_CASE("The strict front end knows which commands are for the prompt only", "[shell][builtins]")
{
    using frontend::CommandUse;
    using frontend::findBuiltinCommand;
    REQUIRE(findBuiltinCommand("ls") != nullptr);
    CHECK(findBuiltinCommand("ls")->use == CommandUse::Files);
    REQUIRE(findBuiltinCommand(".") != nullptr);
    CHECK(findBuiltinCommand(".")->use == CommandUse::PromptOnly);
    REQUIRE(findBuiltinCommand("source") != nullptr);
    CHECK(findBuiltinCommand("source")->use == CommandUse::PromptOnly);
    CHECK(findBuiltinCommand("git") == nullptr);
    CHECK(findBuiltinCommand("") == nullptr);
    CHECK(findBuiltinCommand("zzz") == nullptr);
}
