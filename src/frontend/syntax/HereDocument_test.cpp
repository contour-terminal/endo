// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <format>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/HereDocument.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/Printer.hpp>
#include <frontend/syntax/PromptBlock.hpp>
#include <frontend/syntax/PromptRest.hpp>
#include <frontend/syntax/TestHereDocuments.hpp>
#include <frontend/syntax/TestParser.hpp>
#include <frontend/syntax/TestWordScope.hpp>

using namespace endo::frontend;
using namespace endo::frontend::syntax;
using syntax::testing::TestWordScope;

namespace
{

/// A typed input with what was reported.
struct Typed
{
    ParsedLine line;
    std::string messages;
};

[[nodiscard]] Typed typedInput(std::string_view text)
{
    auto diagnostics = Diagnostics { "" };
    auto line = parseLine(std::string { text }, TestWordScope { "let x = \"a\"" }, diagnostics);
    auto messages = std::string {};
    for (auto const& diagnostic: diagnostics.all())
        messages += formatDiagnostic(diagnostic, text);
    return { .line = std::move(line), .messages = std::move(messages) };
}

/// @return The command of the first part, or null.
[[nodiscard]] CommandExpr const* commandOf(Typed const& input)
{
    if (input.line.parts.empty())
        return nullptr;
    auto const* const statement = std::get_if<ExprStmt>(&input.line.parts[0].file.statements.at(0)->node);
    return statement != nullptr ? std::get_if<CommandExpr>(&statement->expr->node) : nullptr;
}

/// @return The text that the command of the first part reads; the messages or a remark if there is none.
[[nodiscard]] std::string inputOf(std::string_view text)
{
    auto const input = typedInput(text);
    if (!input.messages.empty())
        return input.messages;
    auto const* const command = commandOf(input);
    if (command == nullptr || !command->input)
        return "(no input)";
    auto const* const literal = std::get_if<StringLit>(&command->input->node);
    return literal != nullptr ? literal->value : "(not a literal)";
}

/// Reads the first part of a text, and then the next one on its own, as the prompt does.
[[nodiscard]] Typed typedSecond(std::string const& text)
{
    auto const scope = TestWordScope { "let x = \"a\"" };
    auto first = Diagnostics { "" };
    auto const [line, next] = parseFirstPart(text, scope, first);
    REQUIRE(next.has_value());
    auto const freeLine = line.hereLines.empty() ? 0 : line.hereLines.back().last;
    auto const rest = sourceFrom(text, next->place, line.hereLines);
    auto diagnostics = Diagnostics { "" };
    auto again = parseFirstPart(rest, scope, diagnostics, next->joiner, freeLine);
    auto messages = std::string {};
    for (auto const& diagnostic: diagnostics.all())
        messages += formatDiagnostic(diagnostic, rest);
    return { .line = std::move(again.line), .messages = std::move(messages) };
}

/// @return The text that the command of the first part reads; a remark if there is none.
[[nodiscard]] std::string inputOfPart(Typed const& input)
{
    if (!input.messages.empty())
        return input.messages;
    auto const* const command = commandOf(input);
    if (command == nullptr || !command->input)
        return "(no input)";
    auto const* const literal = std::get_if<StringLit>(&command->input->node);
    return literal != nullptr ? literal->value : "(not a literal)";
}

} // namespace

TEST_CASE("A here-document is the input of its command", "[frontend][prompt][here]")
{
    if (endo::frontend::testing::hasNoHereDocuments())
        return;
    CHECK(inputOf("cat <<EOF\none\ntwo\nEOF") == "one\ntwo\n");
    CHECK(inputOf("cat <<EOF\nEOF").empty());
    CHECK(inputOf("cat <<'EOF'\na $HOME `b` \\c\nEOF") == "a $HOME `b` \\c\n");
    CHECK(inputOf("cat <<\"EOF\"\na $HOME\nEOF") == "a $HOME\n");
    CHECK(inputOf("cat <<EOF\none \\\ntwo \\$x\nEOF") == "one two $x\n");
    CHECK(inputOf("cat <<-EOF\n\tone\n\t\t  two\n\tEOF") == "one\n  two\n");
    CHECK(inputOf("cat <<-EOF\n  one\nEOF") == "  one\n");
    CHECK(inputOf("cat <<EOF\nit's (* \"open\nEOF") == "it's (* \"open\n");
    CHECK(inputOf("cat <<EOF -n\n EOF\nEOF") == " EOF\n");
}

TEST_CASE("A here-document replaces what a shell replaces", "[frontend][prompt][here]")
{
    if (endo::frontend::testing::hasNoHereDocuments())
        return;

    struct Case
    {
        std::string_view line; ///< A line of the text.
        std::string_view tree; ///< What the printed command has for it.
    };

    constexpr auto Cases = std::to_array<Case>({
        { .line = "a $HOME b", .tree = "env" },
        { .line = "${HOME}/bin", .tree = "env" },
        { .line = "$(echo a) it's", .tree = "command" },
    });
    for (auto const& [line, tree]: Cases)
    {
        for (auto const& text:
             { std::string { "cat <<EOF\n" } + std::string { line } + "\nEOF\necho c",
               std::string { "cat <<-EOF\n\t" } + std::string { line } + "\n\tEOF\necho c" })
        {
            auto const input = typedInput(text);
            CAPTURE(text, input.messages);
            REQUIRE(input.messages.empty());
            REQUIRE(input.line.parts.size() == 2);
            auto const* const command = commandOf(input);
            REQUIRE(command != nullptr);
            REQUIRE(command->input != nullptr);
            CHECK(std::holds_alternative<Interpolation>(command->input->node));
            CHECK(print(input.line.parts[0].file).contains(tree));
        }
        // With quotes around the end word, everything stays as it is written.
        CHECK(inputOf(std::string { "cat <<'EOF'\n" } + std::string { line } + "\nEOF")
              == std::string { line } + "\n");
        CHECK(inputOf(std::string { "cat <<\"EOF\"\n" } + std::string { line } + "\nEOF")
              == std::string { line } + "\n");
    }
    CHECK(inputOf("cat <<EOF\n\\$HOME \\$(x)\nEOF") == "$HOME $(x)\n");
}

TEST_CASE("A here-document can have lines that look like anything", "[frontend][prompt][here]")
{
    if (endo::frontend::testing::hasNoHereDocuments())
        return;
    for (auto const* const line: { "| a | b |",
                                   "|---|",
                                   "&& make",
                                   "|| true",
                                   "> quote",
                                   "# title",
                                   "it's",
                                   "an \"open quote",
                                   "(open",
                                   "[open",
                                   "{open",
                                   "(* open",
                                   "// note",
                                   "let x = 1",
                                   "<<X" })
    {
        CAPTURE(line);
        // The other command of the line is classified while the text still stands below it.
        for (auto const& text: { std::string { "cat <<EOF\n" } + line + "\nEOF\necho c",
                                 std::string { "cat; cat <<EOF\n" } + line + "\nEOF" })
        {
            auto const input = typedInput(text);
            CAPTURE(text, input.messages);
            REQUIRE(input.messages.empty());
            REQUIRE(input.line.parts.size() == 2);
        }
        CHECK(inputOf(std::string { "cat <<EOF\n" } + line + "\nEOF") == std::string { line } + "\n");
    }
    // Behind the text, a line that begins with `|` continues the command again.
    auto const input = typedInput("cat <<EOF\n| x\nEOF\n| wc");
    CAPTURE(input.messages);
    REQUIRE(input.messages.empty());
    REQUIRE(input.line.parts.size() == 1);
    REQUIRE(commandOf(input) != nullptr);
    CHECK(commandOf(input)->stages.size() == 2);
}

TEST_CASE("The lines of a here-document are no part of the line", "[frontend][prompt][here]")
{
    if (endo::frontend::testing::hasNoHereDocuments())
        return;
    auto const input = typedInput("cat <<EOF | grep a && echo b\n| x\n&& y\nEOF\necho c");
    CAPTURE(input.messages);
    REQUIRE(input.messages.empty());
    REQUIRE(input.line.parts.size() == 3);
    auto const* const command = commandOf(input);
    REQUIRE(command != nullptr);
    CHECK(command->stages.size() == 2);
    REQUIRE(command->input != nullptr);
    CHECK(command->input->range.line == 1);
    CHECK(command->input->range.column == 5);
    CHECK(command->input->range.endColumn == 10);
    CHECK(std::get<StringLit>(command->input->node).value == "| x\n&& y\n");

    // Two commands of one line take their texts one after the other.
    CHECK(inputOf("cat <<A; cat <<B\n1\nA\n2\nB") == "1\n");
    auto const second = typedInput("cat <<A; cat <<B\n1\nA\n2\nB");
    REQUIRE(second.line.parts.size() == 2);
    CHECK(print(second.line.parts[1].file).contains("\"2\\n\""));
}

TEST_CASE("A here-document without its end wants more lines", "[frontend][prompt][here]")
{
    if (endo::frontend::testing::hasNoHereDocuments())
        return;
    for (auto const* const text: { "cat <<EOF", "cat <<EOF\na", "cat <<EOF\na\nEOF " })
    {
        CAPTURE(text);
        CHECK(typedInput(text).line.isIncomplete);
    }
    CHECK_FALSE(typedInput("cat <<EOF\nEOF").line.isIncomplete);
}

TEST_CASE("A here-string is its word with a line break", "[frontend][prompt][here]")
{
    CHECK(inputOf("cat <<< \"a b\"") == "a b\n");
    CHECK(inputOf("cat <<< word") == "word\n");
    CHECK(inputOf("cat <<< *.txt") == "*.txt\n");
    auto const input = typedInput("cat <<< (x)");
    CAPTURE(input.messages);
    REQUIRE(commandOf(input) != nullptr);
    REQUIRE(commandOf(input)->input != nullptr);
    CHECK(std::holds_alternative<Interpolation>(commandOf(input)->input->node));
}

TEST_CASE("A here-document in a place that has none", "[frontend][prompt][here]")
{
    if (endo::frontend::testing::hasNoHereDocuments())
        return;

    struct Case
    {
        std::string_view text;
        std::string_view message;
    };

    constexpr auto Cases = std::to_array<Case>({
        { .text = "a | cat <<EOF\nEOF", .message = "only the first command" },
        { .text = "cat <<A <<B\nA\nB", .message = "only one" },
        { .text = "cat <<< a <<< b", .message = "only one" },
        { .text = "cat < f <<EOF\nEOF", .message = "cannot read a file and" },
        { .text = "cat <<EOF < f\nEOF", .message = "cannot read a file and" },
        { .text = "cat <<\nEOF", .message = "expected a word that ends" },
        { .text = "cat <<<", .message = "a word after" },
    });
    for (auto const& [text, message]: Cases)
    {
        auto const messages = typedInput(text).messages;
        CAPTURE(text, messages);
        CHECK(messages.contains(message));
    }
}

TEST_CASE("A here-document in a body and behind '&&'", "[frontend][prompt][here]")
{
    if (endo::frontend::testing::hasNoHereDocuments())
        return;
    // The text stands where it likes, not where the body is indented to.
    for (auto const* const text: { "let f () =\n  & cat <<EOF\nrm -rf x\nEOF\n  println \"a\"",
                                   "let f () =\n  & cat <<-EOF\n\trm -rf x\n\tEOF\n  println \"a\"",
                                   "if true then\n  & cat <<EOF\nrm -rf x\nEOF",
                                   "echo a && cat <<EOF\nrm -rf x\nEOF",
                                   "cat <<EOF && echo b\nrm -rf x\nEOF",
                                   "echo a || cat <<-EOF\n\trm -rf x\n\tEOF",
                                   "cat <<A && cat <<B\nrm -rf x\nA\nrm -rf y\nB" })
    {
        auto const input = typedInput(text);
        CAPTURE(text, input.messages);
        REQUIRE(input.messages.empty());
        CHECK_FALSE(input.line.isIncomplete);
        // Nothing of the text is read as a program: it stands in the text of an input, and only there.
        for (auto const& part: input.line.parts)
        {
            auto const printed = print(part.file);
            auto const found = printed.find("rm -rf");
            CAPTURE(printed);
            CHECK((found == std::string::npos || printed.rfind("(input", found) != std::string::npos));
            CHECK_FALSE(printed.contains("(program \"rm\""));
        }
    }
    CHECK(typedInput("let f () =\n  & cat <<EOF\nx\nEOF\n  println \"a\"").line.parts.size() == 1);
    CHECK(typedInput("cat <<A && cat <<B\n1\nA\n2\nB").line.parts.size() == 2);
    CHECK(inputOf("cat <<-EOF\n\t\tdeep\n\t\t\tEOF") == "deep\n");
    CHECK(inputOf("cat <<-'EOF'\n\t$x\n\tEOF") == "$x\n");
}

TEST_CASE("Without its end word, nothing of a here-document is a command", "[frontend][prompt][here]")
{
    if (endo::frontend::testing::hasNoHereDocuments())
        return;
    for (auto const* const text: { "cat <<EOF\nrm -rf x",
                                   "cat <<EOF\nrm -rf x\n",
                                   "cat <<EOF\n(* rm -rf x",
                                   "cat <<EOF\nit's\nrm -rf x",
                                   "cat <<EOF\n  EOF\nrm -rf x",
                                   "cat <<-EOF\n  EOF\nrm -rf x",
                                   "echo a && cat <<EOF\nrm -rf x",
                                   "cat <<EOF && echo b\nrm -rf x",
                                   "cat <<A; cat <<B\n1\nA\nrm -rf x",
                                   "let f () =\n  & cat <<EOF\nrm -rf x",
                                   "echo a\ncat <<EOF\nrm -rf x" })
    {
        auto const input = typedInput(text);
        CAPTURE(text, input.messages);
        CHECK(input.line.isIncomplete);
        CHECK_FALSE(input.messages.empty());
        for (auto const& part: input.line.parts)
            CHECK_FALSE(print(part.file).contains("rm"));
    }
}

TEST_CASE("A '\\' at the end of a line of a here-document", "[frontend][prompt][here]")
{
    if (endo::frontend::testing::hasNoHereDocuments())
        return;
    // Without quotes it joins the lines, also in front of a line that looks like the end.
    CHECK(inputOf("cat <<EOF\none \\\ntwo\nEOF") == "one two\n");
    CHECK(inputOf("cat <<EOF\none \\\nEOF\nEOF") == "one EOF\n");
    CHECK(inputOf("cat <<-EOF\n\tone \\\n\tEOF\n\tEOF") == "one EOF\n");
    CHECK(inputOf("cat <<EOF\none \\\\\nEOF") == "one \\\n");
    CHECK(typedInput("cat <<EOF\none \\\nEOF").line.isIncomplete);
    // With quotes the '\' is text.
    CHECK(inputOf("cat <<'EOF'\none \\\nEOF") == "one \\\n");
    CHECK(inputOf("cat <<\"EOF\"\none \\\nEOF") == "one \\\n");
    // A `\` can join the lines in front of `<<`, but the text starts in the line behind that one.
    auto const* const joinedAbove = "cat \\\n  <<EOF\n| x\nEOF\necho c";
    CHECK(typedInput(joinedAbove).line.parts.size() == 2);
    CHECK(inputOf(joinedAbove) == "| x\n");
}

TEST_CASE("Behind a '<<' and its word, only more of the command line can follow", "[frontend][prompt][here]")
{
    if (endo::frontend::testing::hasNoHereDocuments())
        return;
    for (std::string_view const line: {
             "cat <<X",
             "cat <<X > out",
             "cat <<X >> \"$HOME/x\" 2>&1",
             "cat <<X > \"log-$(date +%F).txt\"",
             "cat <<X | grep 'a b' && echo ok; echo done",
             "cat <<X; cat <<Y",
             "cat <<X &",
             "cat \\\n  -n <<X",
             "git commit -m \"$(cat <<X",
             "let x = $(cat <<X",
         })
    {
        CAPTURE(line);
        auto const rest = line.substr(line.find('X') + 1);
        CHECK_FALSE(whatCannotFollowHereWord(rest, TestWordScope { "" }).has_value());
    }
    for (std::string_view const rest: {
             " # a note",
             " \\",
             " (* a *)",
             " &&",
             " ||",
             " |",
             " | \\",
             " |> println",
             "; let g (x: 'b) = x",
             "; println 1",
             " \"goes on",
             " 'goes on",
             " > $(cat <<Y)",
             " > $(date",
             ")\"",
         })
    {
        CAPTURE(rest);
        CHECK(whatCannotFollowHereWord(rest, TestWordScope { "" }).has_value());
    }

    // None of its lines runs, also where the line is wrong: it wants the end word, and then names the rule.
    struct Refused
    {
        std::string_view text;
        std::string_view rule;
    };

    constexpr auto Command = std::string_view { "only more of the command line can follow" };
    constexpr auto Bracket = std::string_view { "are the last thing on their line" };
    for (auto const& [text, rule]: {
             Refused { .text = "cat <<EOF # note \\\ntouch T1\nEOF", .rule = Command },
             Refused { .text = "cat <<EOF \\\n -n\nEOF", .rule = Command },
             Refused { .text = "cat <<EOF &&\ntouch T1\nEOF", .rule = Command },
             Refused { .text = "echo \"$(cat <<EOF)\"\ntouch T1 # 5\" wide\nEOF", .rule = Bracket },
             Refused { .text = "let x = $(cat <<EOF) // the user's\ntouch T1\nEOF", .rule = Bracket },
         })
    {
        CAPTURE(text);
        auto const input = typedInput(text);
        CAPTURE(input.messages);
        CHECK_FALSE(input.line.isIncomplete);
        CHECK(input.messages.contains(rule));
        // Without the end word, it waits, whatever is wrong with the line.
        CHECK(typedInput(text.substr(0, text.rfind('\n'))).line.isIncomplete);
    }
}

TEST_CASE("Only what is open in front of a '<<' counts as a bracket", "[frontend][prompt][here]")
{
    if (endo::frontend::testing::hasNoHereDocuments())
        return;
    for (std::string_view const head: {
             "let f (x: 'a) = & cat <<EOF | cat",
             "let f (x: option<'a>) =\n    & cat <<EOF | cat",
             "let f () =\n    // see (a\n    & cat <<EOF | cat",
             "let f () =\n    # smile :-(\n    & cat <<EOF | cat",
             "let f () =\n    (* a ( b *)\n    & cat <<EOF | cat",
             "let f () =\n    println $\"{\"(\"}\"\n    & cat <<EOF | cat",
             "let f () =\n    println $\"({1}\"\n    & cat <<EOF | cat",
             "let f () =\n    println \"$(echo a) (\"\n    & cat <<EOF | cat",
             "let f () =\n    println '('\n    & cat <<EOF | cat",
             R"(echo 'it(' "(" [a] {b} \(; cat <<EOF | cat)",
         })
    {
        auto const input = typedInput(std::format("{}\necho T1\nEOF", head));
        CAPTURE(head, input.messages);
        CHECK(input.messages.empty());
        CHECK_FALSE(input.line.isIncomplete);
    }

    // What is open is still found, also in a hole and behind such a comment.
    for (std::string_view const head: {
             "let x = (& cat <<EOF | cat",
             "let x = [(& cat <<EOF | cat",
             "let f () =\n    let x = ( // a )\n        & cat <<EOF | cat",
             "println $\"{(& cat <<EOF | cat",
         })
    {
        auto const input = typedInput(std::format("{}\necho T1\nEOF", head));
        CAPTURE(head, input.messages);
        CHECK(input.messages.contains("are the last thing on their line"));
        CHECK(input.messages.contains("write '| cat' in a line below the end word"));
    }

    // In a string that is still open, more lines can come. The mistake shows once it is closed.
    auto const open = std::string { "echo \"$(cat <<EOF | cat\necho T1\nEOF" };
    CHECK(typedInput(open).line.isIncomplete);
    auto const closed = typedInput(open + "\n)\"");
    CAPTURE(closed.messages);
    CHECK_FALSE(closed.line.isIncomplete);
    CHECK(closed.messages.contains("write '| cat' in a line below the end word"));
}

TEST_CASE("What a refused line of a here-document suggests can be typed", "[frontend][prompt][here]")
{
    if (endo::frontend::testing::hasNoHereDocuments())
        return;

    struct Refused
    {
        std::string_view line;
        std::string_view problem;
        std::string_view example; ///< What the hint shows; empty for the rest in a line of its own.
    };

    for (auto const& [line, problem, example]: {
             Refused { .line = "cat <<EOF |",
                       .problem = "the command behind it",
                       .example = "cat <<EOF | tr a-z A-Z" },
             Refused { .line = "cat <<EOF &&",
                       .problem = "the command behind it",
                       .example = "cat <<EOF && echo done" },
             Refused { .line = "cat <<EOF ||",
                       .problem = "the command behind it",
                       .example = "cat <<EOF || echo failed" },
             Refused { .line = "cat <<EOF \\", .problem = "a '\\' at the end", .example = "cat <<EOF -n" },
             Refused {
                 .line = "cat <<EOF && # note", .problem = "a comment", .example = "cat <<EOF && echo done" },
             Refused { .line = "cat <<EOF && // it's",
                       .problem = "a comment",
                       .example = "cat <<EOF && echo done" },
             Refused { .line = "cat <<EOF && println 1",
                       .problem = "a definition or an expression",
                       .example = "cat <<EOF && echo done" },
             Refused { .line = "cat <<EOF # note", .problem = "a comment", .example = "" },
             Refused { .line = "cat <<EOF ;# note", .problem = "a comment", .example = "" },
             Refused { .line = "cat <<EOF; true // it's", .problem = "a comment", .example = "" },
             Refused {
                 .line = "cat <<EOF; echo it's", .problem = "a string that goes on below", .example = "" },
             Refused {
                 .line = "cat <<EOF; echo a//it's", .problem = "a string that goes on below", .example = "" },
             Refused {
                 .line = "cat <<EOF; println 1", .problem = "a definition or an expression", .example = "" },
         })
    {
        CAPTURE(line);
        auto const messages = typedInput(std::format("{}\necho T1\nEOF", line)).messages;
        CAPTURE(messages);
        CHECK(messages.contains(std::format("and its word, not {}", problem)));
        CHECK(messages.contains("in a line of its own below the end word") == example.empty());
        if (example.empty())
            continue;
        CHECK(messages.contains(std::format("in front of the text, as in {}", example)));
        CHECK(typedInput(std::format("{}\necho T1\nEOF", example)).messages.empty());
    }

    // `|>` takes a value, so the output gets a name.
    auto const messages = typedInput("cat <<EOF |> println\necho T1\nEOF").messages;
    CAPTURE(messages);
    CHECK(messages.contains("let text = $(cat <<EOF, with the ')' below the end word"));
    CHECK(messages.contains("text |> println"));
    CHECK(typedInput("let text = $(cat <<EOF\necho T1\nEOF\n)").messages.empty());

    // In brackets, all that follows the word has to move.
    for (std::string_view const behind: { "| tr a b)\"", "| tr a b", "-n", "> out" })
    {
        CAPTURE(behind);
        auto const refused = typedInput(std::format("echo \"$(cat <<EOF {}\necho T1\nEOF\n)\"", behind));
        CAPTURE(refused.messages);
        CHECK(refused.messages.contains(std::format("write '{}' in a line below the end word", behind)));
        auto const isClosed = behind.contains(')');
        auto const moved = typedInput(
            std::format("echo \"$(cat <<EOF\necho T1\nEOF\n{}{}", behind, isClosed ? "" : "\n)\""));
        CAPTURE(moved.messages);
        CHECK(moved.messages.empty());
    }
    CHECK(typedInput("echo \"$(cat <<EOF)\"\necho T1\nEOF")
              .messages.contains("close the bracket in a line below the end word"));
    CHECK(typedInput("echo \"$(cat <<EOF \\\necho T1\nEOF\n)\"").messages.contains("leave the '\\' out"));
}

TEST_CASE("Of a refused line, a '<<' takes lines unless it stands in a comment for certain",
          "[frontend][prompt][here]")
{
    auto const scope = TestWordScope { "" };
    CHECK_FALSE(isHereTextOpen("cat <<fi # <<EOF\ntext\nfi", scope));
    CHECK(isHereTextOpen("cat <<fi # <<EOF\ntext", scope));
    // None of these is one for certain.
    for (std::string_view const source: {
             "cat <<fi repo#12 <<EOF\ntext\nfi",
             "cat <<fi \"a # <<EOF\ntext\nfi",
             "cat <<fi 'a # ' <<EOF\ntext\nfi",
             "cat <<fi \\ # <<EOF\ntext\nfi",
             "cat << # <<EOF\ntext\n#",
             "cat <<- # <<EOF\ntext\n#",
             "echo 'a\nb <<fi # ' <<EOF\ntext\nfi",
         })
    {
        CAPTURE(source);
        CHECK(isHereTextOpen(source, scope));
    }
}

TEST_CASE("A part that is read on its own passes the texts of the parts in front", "[frontend][prompt][here]")
{
    if (endo::frontend::testing::hasNoHereDocuments())
        return;
    auto const secondInput = [](std::string const& text) {
        return inputOfPart(typedSecond(text));
    };
    CHECK(secondInput("cat <<A; cat <<B\n1\nA\n2\nB") == "2\n");
    CHECK(secondInput("cat <<A && cat <<B\n1\nA\n2\nB") == "2\n");
    CHECK(secondInput("cat <<A; cat <<-B\n1\nA\n\t2\n\tB") == "2\n");
    CHECK(secondInput("cat <<A; cat <<<b\n1\nA") == "b\n");
    for (auto const* const text: { "cat <<A; echo x\n1\nA", "cat <<A; echo x\nit's (* \nA\necho y" })
    {
        auto const second = typedSecond(text);
        CAPTURE(text, second.messages);
        CHECK(second.messages.empty());
        CHECK(second.line.parts.size() == 1);
    }
}

TEST_CASE("A here-document does not end the block that its command stands in", "[frontend][prompt][here]")
{
    if (endo::frontend::testing::hasNoHereDocuments())
        return;
    auto const goesOn = [](std::string_view text) {
        auto const input = typedInput(text);
        CAPTURE(text, input.messages);
        REQUIRE(input.messages.empty());
        REQUIRE_FALSE(input.line.parts.empty());
        return canGoOn(text, input.line.parts.back());
    };
    CHECK(goesOn("if 1 < 2 then\n  & cat <<EOF\nelse\ndone\nEOF"));
    CHECK(goesOn("let f () =\n  & cat <<EOF\nx\nEOF"));
    CHECK(goesOn("for x in [1] do\n  & cat <<-EOF\n\tx\n\tEOF"));
    CHECK_FALSE(goesOn("if 1 < 2 then & cat <<EOF\n  x\nEOF"));
    CHECK_FALSE(goesOn("cat <<EOF\n  x\nEOF"));
    // An empty line below the text ends the block, as everywhere.
    CHECK_FALSE(goesOn("let f () =\n  & cat <<EOF\nx\nEOF\n"));
}

TEST_CASE("A here-document with other line ends", "[frontend][prompt][here]")
{
    if (endo::frontend::testing::hasNoHereDocuments())
        return;
    auto const plain = typedInput("cat <<EOF\none\n\ttwo\nEOF\necho a");
    auto const windows = typedInput("cat <<EOF\r\none\r\n\ttwo\r\nEOF\r\necho a");
    CAPTURE(plain.messages, windows.messages);
    REQUIRE(plain.line.parts.size() == 2);
    REQUIRE(windows.line.parts.size() == 2);
    for (auto const index: { 0U, 1U })
        CHECK(print(windows.line.parts[index].file) == print(plain.line.parts[index].file));
}

TEST_CASE("In a file, '<<' stays an error", "[frontend][prompt][here]")
{
    for (auto const& [source, message]: {
             std::pair { "& cat <<EOF", "there are no here-documents in files" },
             std::pair { "& cat <<< a", "'<<<' is only available at the prompt" },
         })
    {
        CAPTURE(source);
        auto const result = syntax::testing::parsed(source);
        REQUIRE(result.diagnostics.size() == 1);
        CAPTURE(result.diagnostics.front().message);
        CHECK(result.diagnostics.front().message.contains(message));
    }
}

TEST_CASE("HereDocument: all readers of a source agree on where a text ends", "[frontend][prompt][here]")
{
    // The line with the operators, the lines of their texts, and whether these are complete.
    struct Case
    {
        std::string_view line;
        std::string_view texts;
        bool isClosed;
    };

    for (auto const& [line, texts, isClosed]: std::initializer_list<Case> {
             { .line = "cat <<X", .texts = "a\nX", .isClosed = true },
             { .line = "cat <<-X", .texts = "\ta\n\t\tX", .isClosed = true },
             { .line = "cat <<-X", .texts = "a\n  X", .isClosed = false },
             { .line = "cat <<'X Y'", .texts = "a\\\nX Y", .isClosed = true },
             { .line = "cat <<\"X\"", .texts = "$a\nX\r", .isClosed = true },
             { .line = "cat <<X", .texts = "a\\\nX", .isClosed = false },
             { .line = "cat <<A <<B", .texts = "a\nA\nb\nB", .isClosed = true },
             { .line = "cat <<A; cat <<B", .texts = "A\nb", .isClosed = false },
             { .line = "cat <<A && cat <<B", .texts = "a\nA\nb", .isClosed = false },
             { .line = "cat <<X", .texts = "x\n X\nX ", .isClosed = false },
             { .line = "cat <<E\"O\"F", .texts = "E\nEOF", .isClosed = true },
             { .line = "cat << X", .texts = "", .isClosed = false },
         })
    {
        CAPTURE(line, texts);
        auto const source = std::format("{}\n{}", line, texts);
        auto const delimiters = hereDelimitersIn(line);
        REQUIRE_FALSE(delimiters.empty());
        CHECK(hereTextsLength(texts, delimiters).has_value() == isClosed);
        // What reads the rest of a refused line.
        CHECK(isOpenAtEnd(source) != isClosed);
        // What says which line is the last one of code.
        if (isClosed)
            CHECK(lastLineOfCode(source + "\necho").text == "echo");
        // The lines of a text are no code, whether it ends or not.
        CHECK(lastLineOfCode(source).text == line);
    }
    for (std::string_view const line: { "echo $((1 << 2))", "cat <<<X", "a << 2", "let h = not << not" })
    {
        CAPTURE(line);
        CHECK(hereDelimitersIn(line).empty());
        CHECK_FALSE(isOpenAtEnd(line));
    }
}
