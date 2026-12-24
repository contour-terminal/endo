// SPDX-License-Identifier: Apache-2.0
#include <shell/interactive/TestPrompt.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <vector>

/// What the words of a command become.

using namespace endo::interactive::testing;

TEST_CASE("prompt.words.variables")
{
    checkRows(std::vector<PromptRow> {
        { .name = "shell.variable.undefined_expands_to_empty",
          .lines = { "echo $NOT_DEFINED" },
          .output = "\n" },
    });
}

TEST_CASE("prompt.words.variables_with_variables")
{
    checkRows(
        std::vector<PromptRow> {
            { .name = "shell.variable.simple_substitution",
              .lines = { "export GREETING=hello", "echo $GREETING" },
              .output = "hello\n" },
            { .name = "shell.variable.braced_substitution",
              .lines = { "export GREETING=hello", "echo ${GREETING}" },
              .output = "hello\n" },
            { .name = "shell.variable.substitution_in_arguments",
              .lines = { "export PATTERN=ll", "echo hello | grep --color=never $PATTERN" },
              .output = "hello\n" },
            { .name = "shell.variable.multiple_substitutions",
              .lines = { "export FIRST=hello", "export SECOND=world", "echo $FIRST $SECOND" },
              .output = "hello world\n" },
            { .name = "shell.variable.empty_value",
              .lines = { R"(export EMPTY="")", "echo $EMPTY" },
              .output = "\n" },
            // Unlike today, text next to a variable is one word with it.
            { .name = "shell.variable.adjacent_to_text",
              .lines = { "export NAME=world", "echo hello ${NAME} foo", "echo hello${NAME}foo" },
              .output = "hello world foo\nhelloworldfoo\n" },
            { .name = "shell.variable.unset_then_access",
              .lines = { "export MYVAR=value", "unset MYVAR", "echo $MYVAR" },
              .output = "\n" },
            { .name = "shell.variable.underscore_in_name",
              .lines = { "export MY_VAR_NAME=value", "echo $MY_VAR_NAME" },
              .output = "value\n" },
            { .name = "shell.variable.numbers_in_name",
              .lines = { "export VAR123=value", "echo $VAR123" },
              .output = "value\n" },
            { .name = "shell.variable.single_char_name",
              .lines = { "export X=value", "echo $X" },
              .output = "value\n" },
        },
        RowSessions::OnePerRow);
}

TEST_CASE("prompt.words.quotes")
{
    checkRows(std::vector<PromptRow> {
        { .name = "shell.interpolation.empty_string", .lines = { R"(echo "")" }, .output = "\n" },
        { .name = "shell.interpolation.no_variables",
          .lines = { R"(echo "hello world")" },
          .output = "hello world\n" },
        { .name = "shell.interpolation.undefined_variable",
          .lines = { R"(echo "hello $NOT_DEFINED!")" },
          .output = "hello !\n" },
        { .name = "shell.interpolation.special_variable_exit_status",
          .lines = { "true", R"(echo "Exit: $?")" },
          .output = "Exit: 0\n" },
        { .name = "shell.interpolation.command_substitution",
          .lines = { "echo \"Today: $(echo date)\"" },
          .output = "Today: date\n" },
        { .name = "shell.interpolation.escaped_dollar",
          .lines = { R"(echo "Price: \$100")" },
          .output = "Price: $100\n" },
        { .name = "shell.interpolation.escaped_quote",
          .lines = { R"(echo "He said \"hi\"")" },
          .output = "He said \"hi\"\n" },
        { .name = "shell.interpolation.escaped_backslash",
          .lines = { R"(echo "path\\name")" },
          .output = "path\\name\n" },
        // Unlike today: as in other shells, a backslash counts only in front of a few characters.
        { .name = "shell.interpolation.newline_escape",
          .lines = { R"(echo "line1\nline2")" },
          .output = "line1\\nline2\n" },
    });
}

TEST_CASE("prompt.words.quotes_with_variables")
{
    checkRows(
        std::vector<PromptRow> {
            { .name = "shell.interpolation.simple_variable",
              .lines = { "export NAME=world", R"(echo "hello $NAME")" },
              .output = "hello world\n" },
            { .name = "shell.interpolation.braced_variable",
              .lines = { "export NAME=world", R"(echo "hello ${NAME}")" },
              .output = "hello world\n" },
            { .name = "shell.interpolation.multiple_variables",
              .lines = { "export FIRST=hello", "export SECOND=world", R"(echo "$FIRST $SECOND")" },
              .output = "hello world\n" },
            { .name = "shell.interpolation.adjacent_variables",
              .lines = { "export A=foo", "export B=bar", R"(echo "$A$B")" },
              .output = "foobar\n" },
            { .name = "shell.interpolation.braced_and_simple",
              .lines = { "export WHO=alice", R"(echo "hello ${WHO}, or $WHO")" },
              .output = "hello alice, or alice\n" },
            { .name = "shell.interpolation.single_quote_no_interpolation",
              .lines = { "export NAME=world", "echo '$NAME'" },
              .output = "$NAME\n" },
            { .name = "shell.interpolation.mixed_quotes",
              .lines = { "export NAME=world", R"(echo 'hello' "$NAME")" },
              .output = "hello world\n" },
            { .name = "shell.interpolation.nested_command_substitution",
              .lines = { "export MSG=hello", "echo \"Result: $(echo $MSG)\"" },
              .output = "Result: hello\n" },
            { .name = "shell.interpolation.complex_example",
              .lines = { "export WHO=alice",
                         "export COUNT=42",
                         "echo \"User: $WHO, Count: ${COUNT}, $(echo done)\"" },
              .output = "User: alice, Count: 42, done\n" },
        },
        RowSessions::OnePerRow);
}

TEST_CASE("prompt.words.substitution")
{
    checkRows(std::vector<PromptRow> {
        { .name = "shell.subst.command_basic", .lines = { "echo $(echo hello)" }, .output = "hello\n" },
        { .name = "shell.subst.command_multiple_words",
          .lines = { "echo $(echo hello world)" },
          .output = "hello world\n" },
        { .name = "shell.subst.command_with_args",
          .lines = { "echo prefix $(echo middle) suffix" },
          .output = "prefix middle suffix\n" },
        { .name = "shell.subst.newline_trim",
          .lines = { R"(echo "[$(echo hello)]")" },
          .output = "[hello]\n" },
        { .name = "shell.subst.in_pipeline", .lines = { "echo $(echo hello) | cat" }, .output = "hello\n" },
    });
}

TEST_CASE("prompt.words.substitution_with_variables")
{
    checkRows(
        std::vector<PromptRow> {
            { .name = "shell.subst.with_variable",
              .lines = { "export MSG=hello", "echo $(echo $MSG)" },
              .output = "hello\n" },
        },
        RowSessions::OnePerRow);
}

TEST_CASE("prompt.words.here_string")
{
    checkRows(std::vector<PromptRow> {
        { .name = "shell.redirect.herestring",
          .lines = { R"(cat <<< "hello world")" },
          .output = "hello world\n" },
    });
}

TEST_CASE("prompt.words.here_string_with_variables")
{
    checkRows(
        std::vector<PromptRow> {
            { .name = "shell.redirect.herestring_with_variable",
              .lines = { "export GREETING=hello", "cat <<< $GREETING" },
              .output = "hello\n" },
        },
        RowSessions::OnePerRow);
}

TEST_CASE("prompt.words.braces")
{
    checkRows(std::vector<PromptRow> {
        { .name = "shell.expand.brace_comma_list", .lines = { "echo {a,b,c}" }, .output = "a b c\n" },
        { .name = "shell.expand.brace_numeric_range", .lines = { "echo {1..5}" }, .output = "1 2 3 4 5\n" },
        { .name = "shell.expand.brace_alpha_range", .lines = { "echo {a..e}" }, .output = "a b c d e\n" },
        { .name = "shell.expand.brace_with_prefix",
          .lines = { "echo file{1,2}.txt" },
          .output = "file1.txt file2.txt\n" },
        { .name = "shell.expand.brace_with_suffix",
          .lines = { "echo {test,prod}_db" },
          .output = "test_db prod_db\n" },
        { .name = "shell.expand.brace_nested", .lines = { "echo {a,b{1,2}}" }, .output = "a b1 b2\n" },
        { .name = "shell.expand.brace_reverse_range", .lines = { "echo {5..1}" }, .output = "5 4 3 2 1\n" },
        { .name = "shell.expand.brace_alpha_reverse_range",
          .lines = { "echo {e..a}" },
          .output = "e d c b a\n" },
        { .name = "shell.expand.brace_empty_items", .lines = { "echo {a,,c}" }, .output = "a  c\n" },
        { .name = "shell.expand.brace_single_item", .lines = { "echo {a}" }, .output = "{a}\n" },
    });
}

TEST_CASE("prompt.words.tilde")
{
    checkRows(std::vector<PromptRow> {
        { .name = "shell.tilde_in_argument",
          .lines = { "echo HEAD~2", "echo HEAD~", "echo a~b" },
          .output = "HEAD~2\nHEAD~\na~b\n" },
    });
}

TEST_CASE("prompt.words.tilde_with_variables")
{
    // The variable that `~` is read from.
#if defined(_WIN32)
    auto const setHome = std::string { "export USERPROFILE=/home/testuser" };
#else
    auto const setHome = std::string { "export HOME=/home/testuser" };
#endif
    checkRows(
        std::vector<PromptRow> {
            { .name = "shell.expand.tilde_in_path",
              .lines = { setHome, "echo ~/Documents" },
              .output = "/home/testuser/Documents\n" },
            { .name = "shell.expand.tilde_multiple",
              .lines = { setHome, "echo ~ ~" },
              .output = "/home/testuser /home/testuser\n" },
        },
        RowSessions::OnePerRow);
}

#if !defined(_WIN32)

TEST_CASE("prompt.words.tilde_in_front_of_a_program")
{
    // shell.expand.tilde_command, shell.expand.tilde_command_pipeline
    auto prompt = TestPrompt {};
    auto const program = prompt.write("greet", "#!/bin/sh\necho \"hello $1\"\n");
    std::filesystem::permissions(
        program, std::filesystem::perms::owner_exec, std::filesystem::perm_options::add);
    CHECK(prompt("~/greet a").exitCode == 0);
    CHECK(prompt("~/greet b | cat").exitCode == 0);
    CHECK(prompt.output() == "hello a\nhello b\n");
}

#endif
