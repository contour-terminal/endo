// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/PromptLine.hpp>
#include <frontend/syntax/TestParser.hpp>
#include <frontend/syntax/TestWordScope.hpp>

using Catch::Matchers::ContainsSubstring;
using namespace endo::frontend;
using namespace endo::frontend::syntax;
using endo::frontend::syntax::testing::outcome;
using endo::frontend::syntax::testing::TestWordScope;

namespace
{

constexpr auto Definitions = std::string_view {
    "let name = \"a\" ; let xs = [1; 2] ; let now2 () = 3 ; let greet name = name ; let export NAME = \"a\""
};

/// A line that has been read, with what was reported.
struct Read
{
    ParsedLine line;
    std::string messages;
};

[[nodiscard]] Read readText(std::string_view text)
{
    auto diagnostics = Diagnostics { "" };
    auto line = parseLine(std::string { text }, TestWordScope { Definitions }, diagnostics);
    auto messages = std::string {};
    for (auto const& diagnostic: diagnostics.all())
        messages += formatDiagnostic(diagnostic, text);
    return { .line = std::move(line), .messages = std::move(messages) };
}

/// @return What print() makes of each part of a line, behind the messages if there are any.
[[nodiscard]] std::string typed(std::string_view text)
{
    auto const [line, messages] = readText(text);
    auto result = messages;
    for (auto const& part: line.parts)
    {
        CHECK((!messages.empty() || syntax::testing::isSound(part.file)));
        result += (result.empty() ? "" : " ; ") + print(part.file);
    }
    return result;
}

/// @return A text with a blank in place of each line break and the blanks behind it, and none at the end.
[[nodiscard]] std::string replacedBreaks(std::string_view text)
{
    auto result = std::string {};
    for (auto const line: text | std::views::split('\n'))
    {
        auto const part = std::string_view { line };
        auto const start = std::min(part.find_first_not_of(' '), part.size());
        if (start < part.size())
            result += std::format("{}{}", result.empty() ? "" : " ", part.substr(start));
    }
    return result;
}

/// A typed line, and a text that its tree or message has to contain.
struct Case
{
    std::string_view typed;
    std::string_view contains;
};

/// A line at the prompt, and the same in a file.
struct SameCase
{
    std::string_view typed;
    std::string_view inFile;
};

} // namespace

TEST_CASE("PromptVariables: a variable in a longer word is one argument", "[frontend][prompt][words]")
{
    // How `$A` and `$B` are printed.
    constexpr auto A = std::string_view { R"((?| (call env "A") ""))" };
    constexpr auto B = std::string_view { R"((?| (call env "B") ""))" };

    CHECK(typed("echo $A.txt") == std::format("(command (run echo (word (expansion {}) .txt)))", A));
    CHECK(typed("echo ${A}b") == std::format("(command (run echo (word (expansion {}) b)))", A));
    CHECK(typed("echo \"$A bin\"")
          == std::format("(command (run echo (word (interpolate {} \" bin\"))))", A));
    CHECK(typed("echo \"$A\"") == std::format("(command (run echo (word (interpolate {}))))", A));
    CHECK(replacedBreaks(typed("echo $A:$B"))
          == std::format("(command (run echo (word (expansion {}) : (expansion {}))))", A, B));
    CHECK(replacedBreaks(typed("echo $A$B c"))
          == std::format("(command (run echo (word (expansion {}) (expansion {})) c))", A, B));
    CHECK(typed("echo --a=$A") == std::format("(command (run echo (word --a= (expansion {}))))", A));
    CHECK(typed("echo $A#b") == std::format("(command (run echo (word (expansion {}) #b)))", A));
    CHECK(typed("echo ${A}2>f") == std::format("(command (run echo (word (expansion {}) 2) (> f)))", A));
    CHECK(typed("echo .../$A") == std::format("(command (run echo (word .../ (expansion {}))))", A));
    CHECK(typed("echo ~$A") == std::format("(command (run echo (word ~ (expansion {}))))", A));
    // The name of a program and that of a file are one text, too.
    CHECK(typed("$A a.txt") == std::format("(command (run-quoted (word (expansion {})) a.txt))", A));
    CHECK(typed("echo a > $A") == std::format("(command (run echo a (> (word (expansion {})))))", A));
}

TEST_CASE("PromptVariables: what an argument alone gives", "[frontend][prompt][words]")
{
    constexpr auto Variable = std::string_view {
        R"((splat (if (== (?| (call env "A") "") "") (list) (list (?| (call env "A") "")))))"
    };

    CHECK(replacedBreaks(typed("ls $A")) == std::format("(command (run ls {}))", Variable));
    CHECK(replacedBreaks(typed("ls ${A} b")) == std::format("(command (run ls {} b))", Variable));
    CHECK(replacedBreaks(typed("a | b $A>f")) == std::format("(command (run a) (run b {} (> f)))", Variable));
    CHECK(replacedBreaks(typed("kill $(pidof x)"))
          == "(command (run kill (splat (call Prompt.words (? (command (run pidof x)))))))");
    CHECK(replacedBreaks(typed("echo $?"))
          == "(command (run echo (word (expansion (interpolate Prompt.lastExitCode)))))");
}

TEST_CASE("PromptVariables: no word becomes a path from the root", "[frontend][prompt][words]")
{
    // In front of the `/` stands `(Command.notEmpty "message" text)?`.
    constexpr auto Guard = std::string_view { "(? (call Command.notEmpty" };
    constexpr auto Cases = std::to_array<Case>({
        { .typed = "rm -rf $DIR/x", .contains = "$DIR is not set or empty, so '$DIR/x' would mean '/x'" },
        { .typed = "rm -rf \"$DIR/x\"", .contains = "$DIR is not set or empty, so '$DIR/x' would mean '/x'" },
        { .typed = "rm -rf \"$DIR\"/x", .contains = "$DIR is not set or empty, so '$DIR/x' would mean '/x'" },
        { .typed = "rm -rf ${DIR}/* b",
          .contains = "${DIR} is not set or empty, so '${DIR}/*' would mean '/*'" },
        { .typed = "rm -rf $(pwd)/x", .contains = "$(pwd) is empty, so '$(pwd)/x' would mean '/x'" },
        { .typed = "rm -rf \"$(ls \"/a\")/x\"", .contains = "would mean '/x'" },
        { .typed = "rm \"$(git\nlog)/x\" b", .contains = "$(git is empty, so '$(git' would mean '/x'" },
        { .typed = "rm $A$B/x", .contains = "$A$B is not set or empty, so '$A$B/x' would mean '/x'" },
        { .typed = "rm \"$A\"\"$B/x\"", .contains = "$A$B is not set or empty" },
        { .typed = "rm \"\"$A/x", .contains = "would mean '/x'" },
        { .typed = "rm $A{/x,/y}", .contains = "would mean '{/x,/y}'" },
        { .typed = "echo a > $DIR/x", .contains = "would mean '/x'" },
        { .typed = "$DIR/bin/x a", .contains = "would mean '/bin/x'" },
        { .typed = "ls $DIR/src", .contains = "would mean '/src'" },
        { .typed = "a | b \"$DIR/x y\" c", .contains = "'$DIR/x y' would mean '/x y'" },
        { .typed = "rm $DIR/x", .contains = R"x($\"{env \"DIR\" ?| \"\"}/…\")x" },
    });
    for (auto const& [text, part]: Cases)
    {
        CAPTURE(text);
        auto const tree = replacedBreaks(typed(text));
        CHECK_THAT(tree, ContainsSubstring(std::string { Guard }));
        CHECK_THAT(tree, ContainsSubstring(std::string { part }));
    }
    for (auto const* const text: { "rm $DIR",
                                   "rm $A.x/y",
                                   "rm a$DIR/x",
                                   "rm \"$DIR x/y\"",
                                   "echo $?/x",
                                   "echo \"$?/x\"",
                                   "rm $\"{env \"DIR\" ?| \"\"}/x\"",
                                   "println \"$DIR/x\"" })
    {
        CAPTURE(text);
        auto const tree = typed(text);
        CHECK_FALSE(tree.contains("notEmpty"));
        CHECK_FALSE(tree.contains("error"));
    }
}

TEST_CASE("PromptVariables: outputs", "[frontend][prompt][words]")
{
    constexpr auto Cases = std::to_array<SameCase>({
        { .typed = "$(git rev-parse HEAD)", .inFile = "(& git rev-parse HEAD)?" },
        { .typed = "$(& now2)", .inFile = "(& now2)?" },
        { .typed = "$(a | b 'c;d')", .inFile = "(& a | b 'c;d')?" },
        { .typed = "$(git\nlog)", .inFile = "(& git log)?" },
        { .typed = "$(git\nlog\n) |> println", .inFile = "(& git log)? |> println" },
        { .typed = "println \"$(git log \"a b\")\"", .inFile = "println $\"{(& git log 'a b')?}\"" },
        { .typed = "echo \"a $(date '+%d x') b\" c", .inFile = "& echo $\"a {(& date '+%d x')?} b\" c" },
        { .typed = "echo \"a\n$(git\nlog) b\" c", .inFile = "& echo $\"a\n{(& git log)?} b\" c" },
        { .typed = "$(b) |> println", .inFile = "(& b)? |> println" },
        { .typed = "echo $\"{\"$(a)\"}/b\" c", .inFile = "& echo $\"{$\"{(& a)?}\"}/b\" c" },
    });
    for (auto const& [text, inFile]: Cases)
    {
        CAPTURE(text);
        // A file has no string in the hole of another one, but the tree is the same.
        if (text.starts_with("echo $\""))
            CHECK_THAT(typed(text),
                       ContainsSubstring("(interpolate (interpolate (? (command (run a)))) \"/b\")"));
        else
            CHECK(typed(text) == outcome(inFile));
    }
    // A comment in a string hides its end.
    CHECK(readText("echo \"$(git # a)\" b").line.isIncomplete);
    CHECK_THAT(typed("echo \"$(git # a)\" b\necho )"), ContainsSubstring("stands in a comment"));
    CHECK(readText("echo \"$(a)\" b\necho c").line.parts.size() == 2);
    for (auto const* const text: { "echo $(", "echo $(git", "echo \"$(git", "println \"$(git", "$(git" })
    {
        CAPTURE(text);
        CHECK(readText(text).line.isIncomplete);
    }
}

TEST_CASE("PromptVariables: values in expressions", "[frontend][prompt][words]")
{
    constexpr auto Cases = std::to_array<SameCase>({
        { .typed = "let dir = $HOME", .inFile = "let dir = (env \"HOME\" ?| \"\")" },
        { .typed = "let HOME = $HOME", .inFile = "let HOME = (env \"HOME\" ?| \"\")" },
        { .typed = "let user = $(whoami)", .inFile = "let user = (& whoami)?" },
        { .typed = "println \"$HOME\\n\\$a\"", .inFile = "println $\"{(env \"HOME\" ?| \"\")}\\n\\$a\"" },
        { .typed = "if $USER == \"root\" then println \"r\"",
          .inFile = "if (env \"USER\" ?| \"\") == \"root\" then println \"r\"" },
        { .typed = "echo $\"{$HOME}/b\"", .inFile = "& echo $\"{(env \"HOME\" ?| \"\")}/b\"" },
        { .typed = "println $HOME 1", .inFile = "println (env \"HOME\" ?| \"\") 1" },
        { .typed = "$HOME |> println", .inFile = "(env \"HOME\" ?| \"\") |> println" },
    });
    for (auto const& [text, inFile]: Cases)
    {
        CAPTURE(text);
        CHECK(typed(text) == outcome(inFile));
    }
    CHECK(typed("$? + 1") == "(+ Prompt.lastExitCode 1)");
    CHECK(typed("$?") == "Prompt.lastExitCode");
    CHECK(typed("println \"$?\"") == "(call println (interpolate Prompt.lastExitCode))");
}

TEST_CASE("PromptVariables: what stays as it is written", "[frontend][prompt][words]")
{
    CHECK(typed("echo 'a $b' a$ $ $.x a$/b") == "(command (run echo (word \"a $b\") a$ $ $.x a$/b))");
    CHECK(typed("echo \"a$\" \"\\$A\"") == "(command (run echo (word \"a$\") (word \"$A\")))");
    CHECK(typed("println \"5 $\"") == "(call println \"5 $\")");
}

TEST_CASE("PromptVariables: a name of the user is no variable", "[frontend][prompt][words]")
{
    constexpr auto Cases = std::to_array<Case>({
        { .typed = "echo $name", .contains = "(name) for it" },
        { .typed = "echo ${name}", .contains = "(env \"name\"" },
        { .typed = "echo \"a $name\"", .contains = "$\"…{name}…\"" },
        { .typed = "println \"$name\"", .contains = "(name) for it" },
        { .typed = "let a = $name", .contains = "(name) for it" },
        { .typed = "echo $xs", .contains = "...xs" },
        { .typed = "echo $now2", .contains = "(now2 ())" },
        { .typed = "let f x = & echo $x", .contains = "(x) for it" },
        { .typed = "let f x = println \"$x\"", .contains = "(x) for it" },
        { .typed = "xs |> map (fun y -> $y)", .contains = "(y) for it" },
        { .typed = "for f in [\"a\"] do & echo $f", .contains = "(f) for it" },
        { .typed = "match Some \"a\" with | Some z -> $z | None -> \"\"", .contains = "(z) for it" },
        { .typed = "echo $(now2)", .contains = "(now2 ()) for the function, or $(& now2)" },
    });
    for (auto const& [text, part]: Cases)
    {
        CAPTURE(text);
        CHECK_THAT(replacedBreaks(typed(text)), ContainsSubstring(std::string { part }));
    }
    CHECK(readText("echo $NAME \"$NAME\"").messages.empty());
    CHECK(readText("let f (x: str) = x\necho $x").messages.empty());
}

TEST_CASE("PromptVariables: what would silently mean something else is an error", "[frontend][prompt][words]")
{
    constexpr auto Cases = std::to_array<Case>({
        { .typed = "$(a && b)", .contains = "'&&' in '$(…)'" },
        { .typed = "echo $(a; b)", .contains = "';' in '$(…)'" },
        { .typed = "echo \"$(a || b)\"", .contains = "'||' in '$(…)'" },
        { .typed = "echo $(a & b)", .contains = "'&' in '$(…)'" },
        { .typed = "echo $()", .contains = "expected a command after '$('" },
        { .typed = "echo $RANDOM", .contains = "(rand 0 32767)" },
        { .typed = "echo \"$UID\"", .contains = "$(id -u)" },
        { .typed = "echo $_", .contains = "only other shells set" },
        { .typed = "echo $LINES", .contains = "$(tput lines)" },
        { .typed = "kill $PPID", .contains = "write (env \"PPID\" ?| \"\") to read it all the same" },
        { .typed = "echo $path", .contains = "$PATH" },
        { .typed = "echo $HOME\xc3\xa4", .contains = "${HOME}" },
        { .typed = "echo \"$HOME\xc3\xa4\"", .contains = "${HOME}" },
        { .typed = "echo $\xc3\xa4", .contains = "this '$' has no meaning" },
        { .typed = "echo $HOME(1)", .contains = "a value in parentheses cannot touch a word" },
        { .typed = "echo {$A,$B}", .contains = "is still open" },
        { .typed = "echo $((1))", .contains = "$((…))" },
        { .typed = "echo ${A:-b}", .contains = "${…}" },
        { .typed = "let $x = 1", .contains = "expected a name or pattern, but found '$x'" },
        { .typed = "match \"a\" with | \"$x\" -> 1 | _ -> 2", .contains = "is not replaced in this string" },
        { .typed = "println \"a\\qb\"", .contains = "'\\q' is no escape" },
    });
    for (auto const& [text, part]: Cases)
    {
        CAPTURE(text);
        CHECK_THAT(replacedBreaks(typed(text)), ContainsSubstring(std::string { part }));
    }
}

TEST_CASE("PromptVariables: a file has none", "[frontend][prompt][words]")
{
    CHECK_THAT(outcome("& echo $HOME"), ContainsSubstring("'$HOME' is not available in files"));
    CHECK_THAT(outcome("& echo $?"), ContainsSubstring("'$?' is only available at the prompt"));
    CHECK_THAT(outcome("& echo $(date)"), ContainsSubstring("'$(…)' is not available in files"));
    CHECK_THAT(outcome("let a = $HOME"), ContainsSubstring("'$HOME' is not available in files"));
    CHECK_THAT(outcome("println \"$HOME\""), ContainsSubstring("is not replaced in this string"));
}
