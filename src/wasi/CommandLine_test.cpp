// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <wasi/CommandLine.hpp>

using namespace endo::wasi;
using namespace std::string_literals;
using isoline::cli::VerbArguments;
using isoline::cli::VerbOption;

namespace
{

/// Reads a command line that has a file.
VerbArguments parsed(std::vector<char const*> const& words)
{
    auto request = parseCommandLine(words);
    REQUIRE(request);
    REQUIRE(std::holds_alternative<RunFile>(*request));
    return std::get<RunFile>(*request).arguments;
}

} // namespace

TEST_CASE("wasi.CommandLine.options_end_with_the_file")
{
    auto const plain = parsed({ "run", "tool.wasm", "--dir", "a", "--", "-h" });
    CHECK(plain.input == "tool.wasm");
    CHECK(plain.trailing == std::vector { "--dir"s, "a"s, "--"s, "-h"s });
    CHECK(plain.values(VerbOption::Directory).empty());

    auto const marked = parsed({ "run", "--env=A=1", "--", "--dir", "--dir", "" });
    CHECK(marked.input == "--dir");
    CHECK(marked.trailing == std::vector { "--dir"s, ""s });
    CHECK(marked.values(VerbOption::Environment) == std::vector { "A=1"s });

    // Isoline would read the standard input.
    CHECK(parsed({ "run", "-" }).input == "./-");
    CHECK(parsed({ "run", "--", "-" }).input == "./-");
}

TEST_CASE("wasi.CommandLine.grants")
{
    auto const given = parsed({ "run",
                                "--dir",
                                "a::b",
                                "--dir=c",
                                "--read-only-dir",
                                "/",
                                "--cwd",
                                "b",
                                "--env",
                                "NAME",
                                "--allow-connect",
                                "*:443",
                                "--allow-lookup",
                                "*",
                                "--inherit-network",
                                "tool.wasm" });
    CHECK(given.values(VerbOption::Directory) == std::vector { "a::b"s, "c"s });
    CHECK(given.values(VerbOption::ReadOnlyDirectory) == std::vector { "/"s });
    CHECK(given.values(VerbOption::Environment) == std::vector { "NAME"s });
    CHECK(given.values(VerbOption::AllowConnect) == std::vector { "*:443"s });
    CHECK(given.values(VerbOption::AllowLookup) == std::vector { "*"s });
    CHECK(given.option(VerbOption::WorkingDirectory) == "b");
    CHECK(given.isGiven(VerbOption::InheritNetwork));
    CHECK(given.trailing.empty());
}

TEST_CASE("wasi.CommandLine.mistakes")
{
    struct Row
    {
        std::vector<char const*> words;
        std::string_view message;
    };

    for (auto const& [words, message]: {
             Row { .words = { "walk" }, .message = "unknown command 'walk'" },
             Row { .words = { "run" }, .message = "there is no file to run" },
             Row { .words = { "run", "--" }, .message = "there is no file to run" },
             Row { .words = { "run", "" }, .message = "there is no file to run" },
             Row { .words = { "run", "--dir" }, .message = "--dir needs a value: HOST[::GUEST]" },
             Row { .words = { "run", "--inherit-network=no", "f" },
                   .message = "--inherit-network takes no value" },
             Row { .words = { "run", "-x", "f" }, .message = "unknown option '-x'" },
             // Options of Isoline that would do what endo must not do.
             Row { .words = { "run", "--cache-dir=x", "f" }, .message = "unknown option '--cache-dir'" },
             Row { .words = { "run", "--wasi-call-log=x", "f" },
                   .message = "unknown option '--wasi-call-log'" },
         })
    {
        CAPTURE(message);
        auto const request = parseCommandLine(words);
        REQUIRE_FALSE(request);
        CHECK(request.error() == message);
    }
}

TEST_CASE("wasi.CommandLine.help")
{
    for (auto const& words: { std::vector<char const*> {},
                              std::vector { "--help" },
                              std::vector { "run", "-h" },
                              std::vector { "run", "--dir", "x", "--help" } })
    {
        auto const request = parseCommandLine(words);
        REQUIRE(request);
        CHECK(std::holds_alternative<ShowHelp>(*request));
    }
    for (auto const option: GrantOptions)
        CHECK(helpText().contains("  --" + std::string { isoline::cli::rowOf(option).name }));
}
