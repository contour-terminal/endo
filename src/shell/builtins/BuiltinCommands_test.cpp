// SPDX-License-Identifier: Apache-2.0
#include <shell/Shell.hpp>
#include <shell/builtins/InlineCommandDescriptor.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <map>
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

/// Commands with the same effects.
struct SameEffects
{
    std::string_view effects;
    std::vector<std::string_view> commands;
};

/// What each command does with any of its options, as its implementation says. A new command has to be added.
[[nodiscard]] std::vector<SameEffects> effectsOfCommands()
{
    return {
        { .effects = "none", .commands = { "basename", "dirname", "echo", "exit", "tr" } },
        { .effects = "console", .commands = { "clip", "read", "set-user-var" } },
        { .effects = "console, fs.write", .commands = { "rm" } },
        { .effects = "console, fs.read, fs.write", .commands = { "mv" } },
        { .effects = "fs.read",
          .commands = { "cat", "cut", "grep", "head", "ls", "realpath", "sort", "uniq", "wc" } },
        { .effects = "fs.read, clock", .commands = { "find" } },
        { .effects = "fs.read, diverge", .commands = { "tail" } },
        { .effects = "fs.read, fs.write", .commands = { "cp" } },
        { .effects = "fs.read, fs.write, env", .commands = { "history" } },
        { .effects = "fs.read, env", .commands = { "which" } },
        { .effects = "fs.write", .commands = { "ln", "mkdir", "tee", "touch" } },
        { .effects = "fs.write, env, random", .commands = { "mktemp" } },
        { .effects = "process",
          .commands = { ".",
                        "bg",
                        "dirconfig",
                        "fg",
                        "jobs",
                        "kill",
                        "pkill",
                        "source",
                        "source-env",
                        "timeout",
                        "wait" } },
        { .effects = "env",
          .commands = { "cd",
                        "export",
                        "hostname",
                        "nproc",
                        "pgrep",
                        "pidof",
                        "ps",
                        "pwd",
                        "set",
                        "uname",
                        "unset",
                        "whoami" } },
        { .effects = "clock", .commands = { "cal", "date", "sleep" } },
        { .effects = "state", .commands = { "bind" } },
    };
}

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

TEST_CASE("The strict front end knows the effects of all built-in commands", "[shell][builtins][effects]")
{
    auto expected = std::map<std::string_view, std::string_view> {};
    for (auto const& [effects, commands]: effectsOfCommands())
        for (auto const command: commands)
            CHECK(expected.emplace(command, effects).second);

    for (auto const& command: frontend::BuiltinCommands)
    {
        INFO(command.name);
        auto const known = expected.extract(command.name);
        REQUIRE_FALSE(known.empty());
        CHECK(toString(command.effects) == known.mapped());
    }
    CHECK(expected.empty());
}
