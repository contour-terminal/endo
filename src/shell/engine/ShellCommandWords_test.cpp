// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/ShellCommandWords.hpp>

#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>
#include <core/platform/testing/TestWorkingDirectory.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

using namespace endo;
using namespace endo::engine;
using ide::CompletionPlace;

namespace
{

struct TestShell
{
    TestShell()
    {
        std::ignore = files.writeFile("/work/readme.md", "");
        std::ignore = files.writeFile("/work/readings/a", "");
    }

    /// @return The texts that are offered for the last word of a line.
    [[nodiscard]] std::vector<std::string> offered(ide::CompletionSpot const& spot,
                                                   std::string_view text,
                                                   Purpose purpose = Purpose::List)
    {
        auto texts = std::vector<std::string> {};
        for (auto& item: words.complete(spot, text, text.size(), purpose))
            texts.push_back(std::move(item.text));
        std::ranges::sort(texts);
        return texts;
    }

    core::platform::testing::InMemoryFileSystem files;
    core::platform::testing::TestProcessEnvironment environment;
    core::platform::testing::TestWorkingDirectory workingDirectory;
    InMemoryHistory history;
    std::vector<std::string> asked; ///< What the function of the user was asked.
    RegisteredAnswer answer;
    ShellCommandWords words { environment,
                              workingDirectory,
                              history,
                              files,
                              [this](auto const& command, auto const& arguments, auto const& prefix) {
                                  auto all = command;
                                  for (auto const& argument: arguments)
                                      all += " " + argument;
                                  asked.push_back(all + " " + prefix);
                                  return answer;
                              } };
};

[[nodiscard]] ide::CompletionSpot argument(std::string command,
                                           std::vector<std::string> arguments,
                                           std::string const& prefix)
{
    return { .place = CompletionPlace::Argument,
             .written = prefix,
             .prefix = prefix,
             .command = std::move(command),
             .arguments = std::move(arguments) };
}

} // namespace

TEST_CASE("ShellCommandWords: files", "[strict-line]")
{
    auto shell = TestShell {};
    auto const expected = std::vector<std::string> { "/work/readings/", "/work/readme.md" };
    CHECK(shell.offered(argument("cat", {}, "/work/read"), "cat /work/read") == expected);
    auto redirect = argument("cat", {}, "/work/read");
    redirect.place = CompletionPlace::Path;
    CHECK(shell.offered(redirect, "cat > /work/read") == expected);
}

TEST_CASE("ShellCommandWords: a file as the program", "[strict-line]")
{
    auto shell = TestShell {};
    auto program = argument("", {}, "/work/readm");
    program.place = CompletionPlace::Program;
    CHECK(shell.offered(program, "/work/readm") == std::vector<std::string> { "/work/readme.md" });
}

TEST_CASE("ShellCommandWords: files whose names mean something else", "[strict-line]")
{
    auto shell = TestShell {};
    std::ignore = shell.files.writeFile("./-rf", "");
    std::ignore = shell.files.writeFile("./~", "");
    auto const found = shell.offered(argument("rm", {}, ""), "rm ");
    CHECK(std::ranges::contains(found, "./-rf"));
    CHECK(std::ranges::contains(found, "./~"));
    CHECK_FALSE(std::ranges::contains(found, "-rf"));
    CHECK_FALSE(std::ranges::contains(found, "~"));
}

TEST_CASE("ShellCommandWords: options of a built-in command", "[strict-line]")
{
    auto shell = TestShell {};
    CHECK(std::ranges::contains(shell.offered(argument("rm", {}, "--rec"), "rm --rec"), "--recursive"));
}

TEST_CASE("ShellCommandWords: the function of the user comes first", "[strict-line]")
{
    auto shell = TestShell {};
    shell.answer.suggestions =
        std::vector<Completion> { { .text = "release", .description = "", .detail = "" },
                                  { .text = "debug", .description = "", .detail = "" } };
    // Never for the grey text.
    std::ignore = shell.offered(argument("make", { "all" }, "re"), "make all re", Purpose::Suggestion);
    CHECK(shell.asked.empty());
    CHECK(shell.offered(argument("make", { "all" }, "re"), "make all re")
          == std::vector<std::string> { "release" });
    CHECK(shell.asked == std::vector<std::string> { "make all re" });

    // While the word grows, the answer is used again.
    std::ignore = shell.offered(argument("make", { "all" }, "rel"), "make all rel");
    CHECK(shell.asked.size() == 1);
    std::ignore = shell.offered(argument("make", { "all", "x" }, ""), "make all x ");
    CHECK(shell.asked.size() == 2);
}

TEST_CASE("ShellCommandWords: the function of the user is asked again for options", "[strict-line]")
{
    auto shell = TestShell {};
    shell.answer.suggestions = { { .text = "run", .description = "", .detail = "" } };
    CHECK(shell.offered(argument("tool", {}, ""), "tool ") == std::vector<std::string> { "run" });
    // It can offer something else for them.
    shell.answer.suggestions = { { .text = "--user", .description = "", .detail = "" } };
    CHECK(shell.offered(argument("tool", {}, "-"), "tool -") == std::vector<std::string> { "--user" });
    CHECK(shell.offered(argument("tool", {}, "--u"), "tool --u") == std::vector<std::string> { "--user" });
    CHECK(shell.asked == std::vector<std::string> { "tool ", "tool -" });
}

TEST_CASE("ShellCommandWords: a command that was used lately comes first", "[strict-line]")
{
    auto shell = TestShell {};
    auto program = argument("", {}, "c");
    program.place = CompletionPlace::Program;
    auto const scoreOf = [&](std::string_view name) {
        auto const items = shell.words.complete(program, "c", 1, Purpose::List);
        auto const found = std::ranges::find(items, name, &CompletionItem::text);
        REQUIRE(found != items.end());
        return found->score;
    };
    shell.history.add("cut -c 1 a");
    shell.history.add("cat a");
    CHECK(scoreOf("cat") > scoreOf("cut"));
    shell.history.add("cut -c 2 a");
    CHECK(scoreOf("cut") > scoreOf("cat"));
}

TEST_CASE("ShellCommandWords: what a command could have been", "[strict-line]")
{
    auto shell = TestShell {};
    for (auto const* const name: { "/bin/mytool", "/bin/mytool.exe" })
        shell.files.addExecutable(name);
    REQUIRE(shell.environment.set("PATH", "/bin"));
    CHECK(shell.words.closestCommand("ecoh") == "echo");
    CHECK(shell.words.closestCommand("mytol") == "mytool");
    CHECK(shell.words.closestCommand("zzz_unlikely").empty());
    CHECK(shell.words.closestCommand("x").empty());
}

TEST_CASE("ShellCommandWords: the closest folder", "[strict-line]")
{
    auto shell = TestShell {};
    REQUIRE(shell.workingDirectory.changeDirectory("/work").has_value());
    for (auto const* const name: { "/work/projects/endo", "/work/projects/isoline", "/work/bad\033name" })
        shell.files.addDirectory(name);
    shell.files.addFile("/work/projekts", "");
    CHECK(shell.words.closestFolder("/work/projcts") == "/work/projects");
    CHECK(shell.words.closestFolder("/work/projcts/endo") == "/work/projects/endo");
    CHECK(shell.words.closestFolder("/work/projects/isolnie/") == "/work/projects/isoline/");
    // Relative to the working directory.
    CHECK(shell.words.closestFolder("projcts") == "projects");
    CHECK(shell.words.closestFolder("./projcts") == "./projects");
    CHECK(shell.words.closestFolder("projects/../projcts") == "projects/../projects");

    // The corrected one has to exist.
    CHECK(shell.words.closestFolder("/work/projcts/none").empty());
    CHECK(shell.words.closestFolder("/work/zzz_unlikely").empty());
    CHECK(shell.words.closestFolder("/work/bad-name").empty());
    CHECK(shell.words.closestFolder("").empty());
}

TEST_CASE("ShellCommandWords: a function of the user that fails", "[strict-line]")
{
    auto shell = TestShell {};
    shell.answer.errors = { "it failed" };
    CHECK(shell.offered(argument("cat", {}, "/work/readm"), "cat /work/readm")
          == std::vector<std::string> { "/work/readme.md" });
    CHECK(shell.words.takeErrors() == std::vector<std::string> { "it failed" });
    CHECK(shell.words.takeErrors().empty());
}

TEST_CASE("ShellCommandWords: an earlier line", "[strict-line]")
{
    auto shell = TestShell {};
    shell.history.add("git status");
    CHECK(shell.words.earlierLine("git st") == "git status");
    CHECK(shell.words.earlierLine("git status") == std::nullopt);
    CHECK(shell.words.earlierLine("make") == std::nullopt);
}

TEST_CASE("ShellCommandWords: variables of the environment", "[strict-line]")
{
    auto shell = TestShell {};
    for (auto const& [name, value]: std::vector<std::pair<std::string, std::string>> {
             { "MY_EDITOR", "nvim" },
             { "MY_LONG", std::string(39, 'x') + "\u00e4" },
             { "MY_Api_Key", "abc" },
             { "MY_TOKEN", "abc" },
             { "MY_DATABASE", "sql://me:abc@host" },
             { "MY(x86)", "a" },
             { "LINES", "24" },
         })
        REQUIRE(shell.environment.set(name, value).has_value());

    auto spot = ide::CompletionSpot { .place = CompletionPlace::Variable, .written = "MY", .prefix = "MY" };
    auto found = shell.words.complete(spot, "echo $MY", 8, Purpose::List);
    std::ranges::sort(found, {}, &CompletionItem::text);
    auto shown = std::vector<std::pair<std::string, std::string>> {};
    for (auto const& item: found)
        shown.emplace_back(item.text, item.description);
    CHECK(
        shown
        == std::vector<std::pair<std::string, std::string>> { { "MY_Api_Key", "" },
                                                              { "MY_DATABASE", "" },
                                                              { "MY_EDITOR", "nvim" },
                                                              { "MY_LONG", std::string(39, 'x') + "\u2026" },
                                                              { "MY_TOKEN", "" } });

    // `$LINES` is a mistake, but the variable can be removed. There, no file fits.
    spot.prefix = spot.written = "LINE";
    CHECK(shell.offered(spot, "echo $LINE").empty());
    CHECK(shell.offered(argument("unset", {}, "LINE"), "unset LINE") == std::vector<std::string> { "LINES" });
    CHECK(shell.offered(argument("unset", {}, "/work/read"), "unset /work/read").empty());

    // One that is set later is there, too.
    REQUIRE(shell.environment.set("LINEAGE", "x").has_value());
    CHECK(shell.offered(spot, "echo $LINE") == std::vector<std::string> { "LINEAGE" });
}
