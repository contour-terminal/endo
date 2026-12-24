// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include <agent/GitCommand.hpp>

using namespace endo::agent;

TEST_CASE("GitCommand.read_only", "[agent][git]")
{
    for (auto const& call: std::vector<GitCall> {
             { .subcommand = "status", .args = { "--short" } },
             { .subcommand = "log", .args = { "--oneline", "-5", "main..topic" } },
             { .subcommand = "diff", .args = { "--stat", "--exit-code", "HEAD~1" } },
             { .subcommand = "show", .args = { "HEAD:file" } },
             { .subcommand = "blame", .args = { "file" } },
             { .subcommand = "rev-parse", .args = { "HEAD" } },
             { .subcommand = "branch", .args = {} },
             { .subcommand = "branch", .args = { "-a", "-vv" } },
             { .subcommand = "branch", .args = { "--list", "feature/*" } },
             { .subcommand = "tag", .args = {} },
             { .subcommand = "tag", .args = { "-l", "v1.*" } },
             { .subcommand = "remote", .args = { "-v" } },
             { .subcommand = "remote", .args = { "get-url", "origin" } },
             { .subcommand = "stash", .args = { "list" } },
             { .subcommand = "stash", .args = { "show", "-p", "stash@{1}" } },
         })
    {
        CAPTURE(gitCommandLine(call));
        CHECK(classifyGitCall(call) == ToolRisk::ReadOnly);
    }
}

TEST_CASE("GitCommand.asked_about", "[agent][git]")
{
    for (auto const& call: std::vector<GitCall> {
             { .subcommand = "branch", .args = { "topic" } },
             { .subcommand = "branch", .args = { "-d", "topic" } },
             { .subcommand = "branch", .args = { "--list", "-m", "a", "b" } },
             { .subcommand = "tag", .args = { "v1" } },
             { .subcommand = "tag", .args = { "-d", "v1" } },
             { .subcommand = "remote", .args = { "add", "x", "y" } },
             { .subcommand = "remote", .args = { "get-url", "--add" } },
             { .subcommand = "stash", .args = {} },
             { .subcommand = "stash", .args = { "drop" } },
             { .subcommand = "stash", .args = { "clear" } },
             { .subcommand = "diff", .args = { "--output=file" } },
             { .subcommand = "diff", .args = { "--outp", "file" } },
             { .subcommand = "log", .args = { "-p", "--ext-diff" } },
             { .subcommand = "show", .args = { "--textconv" } },
             { .subcommand = "status; rm -rf x", .args = {} },
             { .subcommand = "-c", .args = { "alias.x=!sh", "x" } },
             { .subcommand = "reset", .args = { "--mixed" } },
             { .subcommand = "checkout", .args = { "." } },
             { .subcommand = "config", .args = { "core.pager", "x" } },
             { .subcommand = "fetch", .args = {} },
             { .subcommand = "", .args = {} },
         })
    {
        CAPTURE(gitCommandLine(call));
        CHECK(classifyGitCall(call) == ToolRisk::Unknown);
    }
    CHECK(classifyGitCall({ .subcommand = "commit", .args = { "-m", "x" } }) == ToolRisk::Mutating);
    CHECK(classifyGitCall({ .subcommand = "push", .args = { "origin", "+x" } }) == ToolRisk::Destructive);
    CHECK(classifyGitCall({ .subcommand = "push", .args = { "--force" } }) == ToolRisk::Blocked);
}

TEST_CASE("GitCommand.each_argument_is_one_word", "[agent][git]")
{
    CHECK(gitCommandLine({ .subcommand = "log", .args = { "--oneline", "-5" } }) == "git log --oneline -5");
    CHECK(gitCommandLine({ .subcommand = "status", .args = { "; rm x" } }) == R"(git status "; rm x")");
    CHECK(gitCommandLine({ .subcommand = "status; rm x", .args = {} }) == R"(git "status; rm x")");
    CHECK(quotedWord("") == R"("")");
    CHECK(quotedWord("it's") == R"("it's")");
    CHECK(quotedWord(R"(a"b\c$d)") == R"("a\"b\\c\$d")");
    CHECK(quotedWord("a\nb`") == R"("a\u{a}b\u{60}")");
    CHECK(quotedWord("...x") == R"("...x")");
    CHECK(quotedWord("//x") == R"("//x")");
    CHECK(quotedWord("$(rm x)") == "\"\\$(rm x)\"");
}

TEST_CASE("GitCommand.arguments_from_json", "[agent][git]")
{
    auto const call = gitCall({ { "subcommand", "log" }, { "args", { "-1", 5, "x" } } });
    CHECK(call.subcommand == "log");
    CHECK(call.args == std::vector<std::string> { "-1", "x" });
}
