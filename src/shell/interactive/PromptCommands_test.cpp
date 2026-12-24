// SPDX-License-Identifier: Apache-2.0
#include <shell/interactive/TestPrompt.hpp>

#include <core/platform/SystemInfo.hpp>
#include <core/tui/EditAction.hpp>
#include <core/tui/KeyBindings.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <filesystem>
#include <format>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

/// Commands that only the prompt has, or that behave differently on a terminal.

using namespace endo::interactive::testing;
using namespace std::string_view_literals;
using Catch::Matchers::ContainsSubstring;

namespace
{
/// Whether the terminal of TestPrompt is one. On Windows it is two pipes (WindowsTestPTY), so what is only
/// written for a terminal is not there: variables of the terminal, links, colors and rendered markdown.
#if defined(_WIN32)
constexpr auto HasTerminal = false;
#else
constexpr auto HasTerminal = true;
#endif
} // namespace

TEST_CASE("prompt.unset")
{
    auto prompt = TestPrompt {};
    // shell.builtin.unset_variable, shell.builtin.unset_nonexistent_variable
    REQUIRE(prompt.env.set("MYVAR", "myvalue"));
    CHECK(prompt("unset MYVAR").exitCode == 0);
    CHECK_FALSE(prompt.env.get("MYVAR").has_value());
    CHECK(prompt("unset NOT_DEFINED").exitCode == 0);
    CHECK(prompt.take().empty());

    // shell.builtin.unset_refused_name_is_reported
    CHECK(prompt(R"(unset "A=B")").exitCode == 1);
    CHECK_THAT(prompt.take(), ContainsSubstring("cannot unset 'A=B'"));
}

TEST_CASE("prompt.jobs_that_do_not_exist")
{
    // shell.jobs.fg_is_builtin and the four behind it: the shell answers, not a program of this name.
    auto prompt = TestPrompt {};
    for (auto const& [line, message]: { std::pair { "fg", "there is no job" },
                                        std::pair { "bg", "there is no job" },
                                        std::pair { "fg 999", "there is no job 999" },
                                        std::pair { "bg 999", "there is no job 999" },
                                        std::pair { "wait 999", "there is no job 999" } })
    {
        CAPTURE(line);
        CHECK(prompt(line).exitCode != 0);
        CHECK_THAT(prompt.take(), ContainsSubstring(message));
    }
}

TEST_CASE("prompt.bindings_of_a_directory_config")
{
    auto prompt = TestPrompt { TestPrompt::DirectoryConfigs::Followed };
    std::filesystem::create_directory(prompt.home / "project");
    auto const enter = [&](std::string_view config) {
        prompt.write("project/.local-env.endo", config);
        prompt("cd project")("dirconfig allow --yes");
        INFO(prompt.output());
        REQUIRE(prompt.exitCode == 0);
    };
    // What the keys do, by their names: the order of the bindings means nothing.
    auto const bindings = [&] {
        auto all = std::map<std::string, core::tui::EditAction> {};
        for (auto const& [chord, action]: prompt.session->look().bindings.bindings())
            all.emplace(chord.toString(), action);
        return all;
    };
    using enum core::tui::EditAction;
    constexpr auto Config = R"(uses state

(Shell.bind "ctrl+y" "yank")?
(Shell.unbind "ctrl+z")?
(Shell.bind "f5" "undo")?
)";
    auto const before = bindings();
    REQUIRE(before.at("ctrl+z") == Undo);

    SECTION("what the config has replaced, removed and added is given back")
    {
        enter(Config);
        auto const inside = bindings();
        CHECK(inside.at("ctrl+y") == Yank);
        CHECK(inside.at("f5") == Undo);
        CHECK_FALSE(inside.contains("ctrl+z"));
        prompt("cd ..");
        CHECK(bindings() == before);
    }

    SECTION("what the user has changed since stays")
    {
        enter(Config);
        prompt("bind ctrl+y transpose")("bind -r f5")("bind ctrl+z redo")("cd ..");
        auto const after = bindings();
        CHECK(after.at("ctrl+y") == Transpose);
        CHECK(after.at("ctrl+z") == Redo);
        CHECK_FALSE(after.contains("f5"));
    }

    SECTION("a config that resets the bindings gives back those of the user")
    {
        prompt("bind f6 undo")("bind -r ctrl+z");
        auto const own = bindings();
        enter("uses state\n\n(Shell.resetBindings ())?\n");
        CHECK(bindings() == before);
        prompt("cd ..");
        CHECK(bindings() == own);
    }

    SECTION("a config that fails leaves nothing")
    {
        prompt.write("project/.local-env.endo", std::string { Config } + "(Shell.unbind \"nokey\")?\n");
        prompt("cd project")("dirconfig allow --yes");
        CHECK(bindings() == before);
    }
}

TEST_CASE("prompt.did_you_mean")
{
    auto prompt = TestPrompt {};
    CHECK(prompt("ecoh hi").exitCode == 127);
    CHECK_THAT(prompt.take(), ContainsSubstring("'ecoh' was not found, did you mean 'echo'?"));
    std::ignore = prompt("zzz_unlikely");
    CHECK_FALSE(prompt.take().contains("did you mean"));

    std::filesystem::create_directory(prompt.home / "projects");
    prompt.workingDirectory.addValidPath((prompt.home / "projects").generic_string());
    CHECK(prompt("cd projcts").exitCode == 1);
    CHECK_THAT(prompt.take(), ContainsSubstring(", did you mean 'projects'?"));
    CHECK(prompt("cd zzz_unlikely").exitCode == 1);
    CHECK_FALSE(prompt.take().contains("did you mean"));
}

TEST_CASE("prompt.a_command_that_was_meant_as_an_alias")
{
    auto prompt = TestPrompt {};
    CHECK(prompt("let echo = & echo hi").exitCode == 0);
    CHECK_THAT(prompt.take(), ContainsSubstring("this runs 'echo' once"));
    CHECK(prompt("let said = & echo hi").exitCode == 0);
    CHECK_FALSE(prompt.take().contains("once"));
}

TEST_CASE("prompt.set_user_var")
{
    // ShellIntegration.set_user_var_builtin_writes_to_the_terminal
    auto prompt = TestPrompt {};
    for (auto const* const name: { "FOO", "my_app.tab-1" })
    {
        CHECK(prompt(std::format("set-user-var {} bar", name)).exitCode == 0);
        auto const sent = std::format("\033]1337;SetUserVar={}=YmFy\033\\", name);
        CHECK(prompt.take() == (HasTerminal ? sent : std::string {}));
    }
}

TEST_CASE("prompt.function_with_rest")
{
    // shell.variadic_function_pipe. Unlike today, such a function cannot stand in front of a pipe.
    auto prompt = TestPrompt {};
    std::ignore = prompt("let greet ...names = & echo hello ...names");
    CHECK(prompt("greet a b").exitCode == 0);
    CHECK(prompt.take() == "hello a b\n");
    CHECK(prompt("greet a | cat").exitCode == 1);
    CHECK(prompt.take().starts_with("error: 'greet' is a function"));
}

#if !defined(_WIN32)

TEST_CASE("prompt.variables_of_a_job")
{
    // shell.spawn.env_block_reaches_background_jobs
    auto prompt = TestPrompt {};
    auto const file = (prompt.home / "job").generic_string();
    std::ignore = prompt(std::format(R"(& {{ A = "1" }} sh -c 'echo "[$A]" > {}' &)", file));
    std::ignore = prompt("wait");
    CHECK(prompt("sh -c 'echo \"[$A]\"'").take().ends_with("[]\n"));
    CHECK(prompt(std::format("cat {}", file)).take() == "[1]\n");
}

#endif

TEST_CASE("prompt.cat.binary_file")
{
    // shell.builtin.cat_binary_file_refuses_output
    auto prompt = TestPrompt {};
    auto const file = prompt.write("binary.dat", "hello\0world"sv);
    // Only a terminal is kept from the bytes of a binary file.
    CHECK(prompt(std::format("cat {}", file.generic_string())).exitCode == (HasTerminal ? 1 : 0));
    CHECK(prompt.output().contains("world") == !HasTerminal);
}

TEST_CASE("prompt.cat.markdown")
{
    auto prompt = TestPrompt {};
    auto const page =
        prompt.write("page.md", "# Title\n\nSee [Docs](https://endo-lang.org/).\n").generic_string();
    auto const text = prompt.write("text.md", "Hello\n").generic_string();

    if constexpr (HasTerminal)
    {
        // shell.builtin.cat_markdown_renders_on_tty: a link, and a title of double height.
        CHECK(prompt(std::format("cat {}", page)).exitCode == 0);
        auto const shown = prompt.take();
        for (auto const part:
             { "\033]8;;https://endo-lang.org/\033\\"sv, "\033#3"sv, "\033#4"sv, "Title"sv, "Docs"sv })
        {
            CAPTURE(part);
            CHECK(shown.contains(part));
        }
        CHECK_FALSE(shown.contains("# Title"));
        CHECK_FALSE(shown.contains("[Docs]("));

        // shell.builtin.cat_markdown_is_indented_by_default, .._indent_flag_overrides_the_default
        CHECK(prompt(std::format("cat {}", text)).take().contains(" Hello"));
        CHECK(prompt(std::format("cat --indent 5 {}", text)).take().contains("     Hello"));
        // shell.builtin.cat_markdown_indent_zero_hugs_the_left_edge
        auto const atTheEdge = prompt(std::format("cat --indent=0 {}", text)).take();
        CHECK(atTheEdge.contains("Hello"));
        CHECK_FALSE(atTheEdge.contains(" Hello"));
    }
    else
    {
        // The files as they are.
        CHECK(prompt(std::format("cat {}", page)).exitCode == 0);
        CHECK(prompt.take().contains("# Title"));
        CHECK(prompt(std::format("cat {}", text)).take().contains("Hello"));
    }
}

TEST_CASE("prompt.ls.links")
{
    // shell.builtin.ls_emits_osc8_hyperlinks_on_tty and the two behind it. The command `ls` writes plain
    // names; the links are those of the table that a list of files is shown as.
    auto prompt = TestPrompt {};
    prompt.write("plain.txt", "x");
    prompt.write("with space.txt", "y");
    std::filesystem::create_directory(prompt.home / "subdir");
    auto const folder = prompt.home.path().generic_string();
    auto const linkTo = [&](std::string_view name) {
        return std::format("]8;;file://{}{}/{}", core::platform::cachedHostName(), folder, name);
    };

    auto const listing = prompt(std::format("(ls \"{}\")?", folder)).take();
    CHECK(prompt.exitCode == 0);
    CHECK(listing.contains("plain.txt"));
    CHECK(listing.contains(linkTo("plain.txt")) == HasTerminal);
    CHECK(listing.contains(linkTo("with%20space.txt")) == HasTerminal);
    CHECK(listing.contains("\033]8;;\033\\") == HasTerminal);

    auto const folders = prompt(std::format("ls {} |> filter _.isDir", folder)).take();
    CHECK(folders.contains("subdir"));
    CHECK(folders.contains(linkTo("subdir")) == HasTerminal);
    CHECK_FALSE(folders.contains("plain.txt"));

    std::ignore = prompt("Shell.hyperlinks <- false");
    auto const withoutLinks = prompt(std::format("(ls \"{}\")?", folder)).take();
    CHECK(withoutLinks.contains("plain.txt"));
    CHECK_FALSE(withoutLinks.contains("]8;;file://"));
    // It still has its colors.
    CHECK(withoutLinks.contains("\033[") == HasTerminal);
}
