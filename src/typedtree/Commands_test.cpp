// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>
#include <catch2/matchers/catch_matchers_range_equals.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <typedtree/TestText.hpp>
#include <typedtree/TestTree.hpp>
#include <typedtree/Text.hpp>
#include <typedtree/Validator.hpp>

using namespace endo::typedtree;
using namespace endo::typedtree::test;

/// @file Commands_test.cpp
/// Tests of the node `command`, from the text to the validator.

namespace
{

/// Around the commands of these tests. The types that TextAround has are followed by: 7 the built-in
/// `Error`, 8 `result<unit, Error>`, 9 `result<str, Error>`, 10 `list<str>`, 11 a type `Error` of the module
/// `M`, 12 a `result` with it, 13 `lazy` and 14 `seq` of the types 8 and 3, 15 `result<unit, str>`, 16
/// `fun unit (result<unit, Error>)`, 17 `lazy` and 18 `seq` of the type 16, and 19 `list<i64>`.
TextAround around()
{
    auto text = TextAround {};
    text.types += R"( (7 (named "builtin" "Error")) (8 (result 2 7)) (9 (result 3 7)) (10 (list 3)))"
                  R"( (11 (named "M" "Error")) (12 (result 2 11)) (13 (lazy 8)) (14 (seq 3)))"
                  R"( (15 (result 2 3)) (16 (fun 2 8)) (17 (lazy 16)) (18 (seq 16)) (19 (list 0)))";
    text.uses = R"( (record "builtin" "Error" 0 (field "code" 0) (field "message" 3)))"
                R"( (opaque "M" "Error" 0) (command "grep"))";
    return text;
}

/// @return A `command` with these parts that prints.
std::string printing(std::string_view parts)
{
    return std::string { "(command print 8 @1:1-1:2 " }.append(parts).append(")");
}

/// @return A `command` with one stage that is a program with these arguments and redirects.
std::string withArguments(std::string_view parts)
{
    return printing(std::string { "(program @1:1-1:2 (string \"a\" 3 @1:1-1:2) " }.append(parts).append(")"));
}

/// @return A tree with this text as its only statement.
std::string statement(std::string_view expression, std::string_view type = "8")
{
    return around().statement(expression, type);
}

/// @return Only the messages of the errors in a text.
Messages messagesIn(std::string_view text)
{
    auto messages = Messages {};
    std::ranges::transform(errorsOf(text), std::back_inserter(messages), &TextError::message);
    return messages;
}

constexpr auto Program = std::string_view { "(program @1:1-1:2 (string \"a\" 3 @1:1-1:2))" };
constexpr auto Variable = std::string_view { R"((set "A" @1:1-1:2 (string "a" 3 @1:1-1:2)))" };
constexpr auto Input = std::string_view { "(input @1:1-1:2 (string \"a\" 3 @1:1-1:2))" };
constexpr auto Number = std::string_view { "(int 1 0 @1:1-1:2)" };

/// @return Several texts, separated by spaces.
std::string joined(std::initializer_list<std::string_view> parts)
{
    auto result = std::string {};
    for (auto const part: parts)
        result.append(part).append(" ");
    return result;
}

/// A place in a `command` where an expression stands.
struct OperandForm
{
    std::string_view name;   ///< The form around the expression.
    std::string_view before; ///< The text of the parts up to the expression.
    std::string_view after;  ///< The text of the parts behind it.
};

constexpr auto OperandForms = std::to_array<OperandForm>({
    { .name = "set",
      .before = R"((set "A" @1:1-1:2 )",
      .after = R"() (program @1:1-1:2 (string "a" 3 @1:1-1:2)))" },
    { .name = "input",
      .before = "(input @1:1-1:2 ",
      .after = R"() (program @1:1-1:2 (string "a" 3 @1:1-1:2)))" },
    { .name = "program", .before = "(program @1:1-1:2 ", .after = ")" },
    { .name = "argument", .before = R"((builtinCommand "grep" @1:1-1:2 )", .after = ")" },
    { .name = "pattern", .before = R"((builtinCommand "grep" @1:1-1:2 (pattern @1:1-1:2 )", .after = "))" },
    { .name = "redirect",
      .before = R"((builtinCommand "grep" @1:1-1:2 (redirect output @1:1-1:2 )",
      .after = "))" },
});

/// @return A statement with a `command` that has this expression in one of its forms.
std::string withOperand(OperandForm const& form, std::string_view operand)
{
    return statement(printing(std::string { form.before }.append(operand).append(form.after)));
}

/// @return An expression of type `unit` that runs a command and ignores its result.
std::string ignoring(std::string_view command)
{
    return std::string { "(match 2 @1:1-1:2 " }.append(command).append(
        " (arm (wildcard 8 @1:1-1:2) (unit 2 @1:1-1:2)))");
}

/// A tree that breaks one rule about commands.
struct BrokenCommand
{
    std::string rule;    ///< What is broken; the name of the test section.
    std::string text;    ///< The tree.
    std::string message; ///< The only error expected.
};

std::vector<BrokenCommand> brokenCommands()
{
    auto const inModule = [](std::string const& text) {
        return replaced(text, "script", "module");
    };
    return {
        {
            .rule = "print gives no text",
            .text = statement("(command print 9 @1:1-1:2 " + std::string { Program } + ")", "9"),
            .message = "command has type (result str Error), expected (result unit Error)",
        },
        {
            .rule = "capture gives a text",
            .text = statement("(command capture 8 @1:1-1:2 " + std::string { Program } + ")"),
            .message = "command has type (result unit Error), expected (result str Error)",
        },
        {
            .rule = "the type is a result",
            .text = statement("(command print 2 @1:1-1:2 " + std::string { Program } + ")", "2"),
            .message = "command has type unit, expected (result unit Error)",
        },
        {
            .rule = "the error is a record",
            .text = statement("(command print 15 @1:1-1:2 " + std::string { Program } + ")", "15"),
            .message = "command has type (result unit str), expected (result unit Error)",
        },
        {
            .rule = "the error is the built-in one",
            .text = statement("(command print 12 @1:1-1:2 " + std::string { Program } + ")", "12"),
            .message = "command has type (result unit M.Error), expected (result unit Error)",
        },
        {
            .rule = "the built-in Error has a code and a message",
            .text = replaced(statement(printing(Program)), "(field \"message\" 3)", ""),
            .message = "type 'Error' must be the record { code: i64; message: str }",
        },
        {
            .rule = "an unknown mode",
            .text = statement("(command quiet 8 @1:1-1:2 " + std::string { Program } + ")"),
            .message = "command: expected one of print, capture, found 'quiet'",
        },
        {
            .rule = "no stage",
            .text = statement(printing(Variable)),
            .message = "command has no stages",
        },
        {
            .rule = "a variable behind the input",
            .text = statement(printing(joined({ Input, Variable, Program }))),
            .message = "command: 'set' cannot stand after 'input'",
        },
        {
            .rule = "a variable behind a stage",
            .text = statement(printing(joined({ Program, Variable }))),
            .message = "command: 'set' cannot stand after 'program'",
        },
        {
            .rule = "an input behind a stage",
            .text = statement(printing(joined({ Program, Input }))),
            .message = "command: 'input' cannot stand after 'program'",
        },
        {
            .rule = "two inputs",
            .text = statement(printing(joined({ Input, Input, Program }))),
            .message = "command: 'input' stands twice",
        },
        {
            .rule = "an expression between the parts",
            .text = statement(printing(joined({ Program, Number }))),
            .message = "command: expected a part of a command, found 'int'",
        },
        {
            .rule = "a pattern outside of the arguments",
            .text = statement(printing("(pattern @1:1-1:2 (string \"a\" 3 @1:1-1:2))")),
            .message = "command: expected a part of a command, found 'pattern'",
        },
        {
            .rule = "a pattern as the name of a program",
            .text = statement(printing("(program @1:1-1:2 (pattern @1:1-1:2 (string \"a\" 3 @1:1-1:2)))")),
            .message = "unknown node 'pattern'",
        },
        {
            .rule = "a pattern as a target",
            .text = statement(withArguments("(redirect output @1:1-1:2 (pattern @1:1-1:2 "
                                            "(string \"a\" 3 @1:1-1:2)))")),
            .message = "unknown node 'pattern'",
        },
        {
            .rule = "a program without a name",
            .text = statement(printing("(program @1:1-1:2)")),
            .message = "program: expected the name of the program, found ')'",
        },
        {
            .rule = "a variable without a name",
            .text = statement(printing(joined({ replaced(Variable, "\"A\"", "\"\""), Program }))),
            .message = "'' cannot be the name of a variable",
        },
        {
            .rule = "a variable that starts with a digit",
            .text = statement(printing(joined({ replaced(Variable, "\"A\"", "\"1A\""), Program }))),
            .message = "'1A' cannot be the name of a variable",
        },
        {
            .rule = "a variable with another character",
            .text = statement(printing(joined({ replaced(Variable, "\"A\"", "\"A=B\""), Program }))),
            .message = "'A=B' cannot be the name of a variable",
        },
        {
            .rule = "a variable set twice",
            .text = statement(printing(joined({ Variable, Variable, Program }))),
            .message = "command sets 'A' twice",
        },
        {
            .rule = "a variable that is no text",
            .text = statement(printing(joined({ "(set \"A\" @1:1-1:2 (int 1 0 @1:1-1:2))", Program }))),
            .message = "the child of set has type i64, expected str",
        },
        {
            .rule = "an input that is no text",
            .text = statement(printing(joined({ "(input @1:1-1:2 (int 1 0 @1:1-1:2))", Program }))),
            .message = "the child of input has type i64, expected str",
        },
        {
            .rule = "a program whose name is no text",
            .text = statement(printing("(program @1:1-1:2 (int 1 0 @1:1-1:2))")),
            .message = "the name of a program has type i64, expected str",
        },
        {
            .rule = "an argument that is no text",
            .text = statement(withArguments(Number)),
            .message = "an argument of command has type i64, expected str or (list str)",
        },
        {
            .rule = "an argument that is a list of numbers",
            .text = statement(withArguments("(list 19 @1:1-1:2)")),
            .message = "an argument of command has type (list i64), expected str or (list str)",
        },
        {
            .rule = "a pattern that is no text",
            .text = statement(withArguments("(pattern @1:1-1:2 (list 10 @1:1-1:2))")),
            .message = "the child of pattern has type (list str), expected str",
        },
        {
            .rule = "a target that is no text",
            .text = statement(withArguments("(redirect input @1:1-1:2 (int 1 0 @1:1-1:2))")),
            .message = "the child of redirect has type i64, expected str",
        },
        {
            .rule = "an argument behind a redirect",
            .text = statement(withArguments("(redirect errorsToOutput @1:1-1:2) (string \"b\" 3 @1:1-1:2)")),
            .message = "program: an argument cannot stand after a redirect",
        },
        {
            .rule = "a redirect without a target",
            .text = statement(withArguments("(redirect output @1:1-1:2)")),
            .message = "redirect has no child, expected 1",
        },
        {
            .rule = "a target that is not used",
            .text = statement(withArguments("(redirect errorsToOutput @1:1-1:2 (string \"b\" 3 @1:1-1:2))")),
            .message = "redirect errorsToOutput has a child, expected none",
        },
        {
            .rule = "a built-in command that uses does not list",
            .text = statement(printing("(builtinCommand \"sort\" @1:1-1:2)")),
            .message = "command 'sort' is not listed in uses",
        },
        {
            .rule = "a built-in command listed twice",
            .text = replaced(
                statement(printing(Program)), R"((command "grep"))", R"((command "grep") (command "grep"))"),
            .message = "command 'grep' is listed twice in uses",
        },
        {
            .rule = "a built-in command listed before a type",
            .text = around().onlyUses(R"((command "a") (opaque "M" "T" 0))"),
            .message = "'opaque' cannot stand after 'command'",
        },
        {
            .rule = "a command in a lazy",
            .text = statement("(lazy 13 @1:1-1:2 (captures) " + printing(Program) + ")", "13"),
            .message = "command stands in a lazy",
        },
        {
            .rule = "a command in a seq",
            .text = statement("(seq 14 @1:1-1:2 (captures) (match 2 @1:1-1:2 " + printing(Program)
                                  + " (arm (wildcard 8 @1:1-1:2) (unit 2 @1:1-1:2))))",
                              "14"),
            .message = "command stands in a seq",
        },
        {
            .rule = "a command in the top-level code of a module",
            .text = inModule(statement(printing(Program))),
            .message = "command stands in the top-level code of a module",
        },
        {
            .rule = "a mark",
            .text = statement("(command print 8 @1:1-1:2 (marks (0 index)) " + std::string { Program } + ")"),
            .message = "unexpected mark index",
        },
        {
            .rule = "a range that ends before it starts",
            .text = statement(withArguments("(redirect errorsToOutput @1:2-1:1)")),
            .message = "redirect has an invalid range",
        },
        {
            .rule = "a wrong operand",
            .text = statement(withArguments("(string \"b\" 3 @1:2-1:1)")),
            .message = "string has an invalid range",
        },
    };
}

} // namespace

TEST_CASE("Commands.a_broken_rule_is_reported")
{
    auto const broken = GENERATE(from_range(brokenCommands()));
    DYNAMIC_SECTION(broken.rule)
    {
        CHECK(messagesIn(broken.text) == Messages { broken.message });
    }
}

namespace
{
/// @return The text of a script as that of a session.
std::string asSession(std::string_view script)
{
    return replaced(script, R"(3 "t.endo" script)", R"(4 "" session "session:1")");
}
} // namespace

TEST_CASE("Commands.only_a_session_runs_in_the_background")
{
    auto const command = "(command print background 8 @1:1-1:2 " + std::string { Program } + ")";
    constexpr auto Outside =
        std::string_view { "a command in the background stands outside the main of a session" };
    SECTION("in its main")
    {
        auto const tree = fromText(asSession(statement(command)));
        REQUIRE(tree.has_value());
        CHECK_THAT(messagesOf(*tree), Catch::Matchers::IsEmpty());
        auto const written = toText(*tree);
        CHECK(written.contains("(command print background "));
        auto const again = fromText(written);
        REQUIRE(again.has_value());
        CHECK(toText(*again) == written);
    }
    SECTION("not in a script")
    {
        CHECK(messagesIn(statement(command)) == Messages { std::string { Outside } });
    }
    SECTION("not in a function")
    {
        auto const function = around().body(command);
        auto const text = replaced(function,
                                   R"((type 1) (arity 1) (generics) (params (0 "x" 0)))",
                                   R"((type 16) (arity 1) (generics) (params (0 "x" 2)))");
        CHECK(messagesIn(asSession(text)) == Messages { std::string { Outside } });
    }
    SECTION("not in a lambda")
    {
        auto const lambda =
            R"((lambda 16 @1:1-1:2 (params (0 "x" 2)) (captures) (notChecked) )" + command + ")";
        CHECK(messagesIn(asSession(statement(lambda, "16"))) == Messages { std::string { Outside } });
    }
    SECTION("not with its output captured")
    {
        auto const capturing = replaced(replaced(command, "print", "capture"), " 8 ", " 9 ");
        CHECK(messagesIn(asSession(statement(capturing, "9")))
              == Messages { "a command in the background captures its output" });
    }
}

TEST_CASE("Commands.only_a_session_sends_output_to_the_errors")
{
    auto const text = statement(withArguments("(redirect outputToErrors @1:1-1:2)"));
    CHECK_THAT(messagesIn(asSession(text)), Catch::Matchers::IsEmpty());
    CHECK(messagesIn(text) == Messages { "redirect outputToErrors stands outside a session" });
    auto const withFile =
        statement(withArguments("(redirect outputToErrors @1:1-1:2 (string \"b\" 3 @1:1-1:2))"));
    CHECK(messagesIn(asSession(withFile))
          == Messages { "redirect outputToErrors has a child, expected none" });
}

TEST_CASE("Commands.operands_are_checked_in_every_form")
{
    auto const form = GENERATE(from_range(OperandForms));
    DYNAMIC_SECTION(form.name)
    {
        CHECK(messagesIn(withOperand(form, "(local 9 3 @1:1-1:2)")) == Messages { "unknown local 9" });
        CHECK(messagesIn(withOperand(form,
                                     R"((if 3 @1:1-1:2 (int 1 0 @1:1-1:2) (string "a" 3 @1:1-1:2) )"
                                     R"((string "b" 3 @1:1-1:2)))"))
              == Messages { "child 1 of if has type i64, expected bool" });
    }
}

TEST_CASE("Commands.the_ranges_of_all_forms_are_checked")
{
    struct Row
    {
        std::string_view form;
        std::string_view parts; ///< With one range that ends before it starts.
        std::string_view message;
    };

    static constexpr auto Rows = std::to_array<Row>({
        { .form = "set",
          .parts = R"((set "A" @1:2-1:1 (string "a" 3 @1:1-1:2)) (builtinCommand "grep" @1:1-1:2))",
          .message = "set has an invalid range" },
        { .form = "input",
          .parts = R"((input @1:2-1:1 (string "a" 3 @1:1-1:2)) (builtinCommand "grep" @1:1-1:2))",
          .message = "input has an invalid range" },
        { .form = "program",
          .parts = R"((program @1:2-1:1 (string "a" 3 @1:1-1:2)))",
          .message = "a stage of command has an invalid range" },
        { .form = "builtinCommand",
          .parts = R"((builtinCommand "grep" @1:2-1:1))",
          .message = "a stage of command has an invalid range" },
        { .form = "pattern",
          .parts = R"((builtinCommand "grep" @1:1-1:2 (pattern @1:2-1:1 (string "a" 3 @1:1-1:2))))",
          .message = "pattern has an invalid range" },
        { .form = "redirect",
          .parts = R"((builtinCommand "grep" @1:1-1:2 (redirect errorsToOutput @1:2-1:1)))",
          .message = "redirect has an invalid range" },
    });
    auto const row = GENERATE(from_range(Rows));
    DYNAMIC_SECTION(row.form)
    {
        CHECK(messagesIn(statement(printing(row.parts))) == Messages { std::string { row.message } });
    }
}

TEST_CASE("Commands.places_where_a_command_can_stand")
{
    auto const lambda =
        R"((lambda 16 @1:1-1:2 (params (0 "x" 2)) (captures) (notChecked) )" + printing(Program) + ")";
    auto const ignored = ignoring(printing(Program));
    SECTION("in a lambda in a lazy")
    {
        auto const text = statement("(lazy 17 @1:1-1:2 (captures) " + lambda + ")", "17");
        CHECK_THAT(messagesIn(text), Catch::Matchers::IsEmpty());
    }
    SECTION("in a lambda in a seq")
    {
        auto const text = statement("(seq 18 @1:1-1:2 (captures) (yield 2 @1:1-1:2 " + lambda + "))", "18");
        CHECK_THAT(messagesIn(text), Catch::Matchers::IsEmpty());
    }
    SECTION("in a finally part")
    {
        auto const text = statement("(tryFinally 2 @1:1-1:2 (unit 2 @1:1-1:2) " + ignored + ")", "2");
        CHECK_THAT(messagesIn(text), Catch::Matchers::IsEmpty());
    }
    SECTION("in the body of a tryWith")
    {
        auto const text = statement("(tryWith 0 2 @1:1-1:2 (catches 8) " + ignored
                                        + " (arm (wildcard 8 @1:1-1:2) (unit 2 @1:1-1:2)))",
                                    "2");
        CHECK_THAT(messagesIn(text), Catch::Matchers::IsEmpty());
    }
    SECTION("in a lambda that captures a local only for it")
    {
        auto const text = statement(R"((block 16 @1:1-1:2 (cleanup) )"
                                    R"((let 0 "v" 2 @1:1-1:2 (string "a" 3 @1:1-1:2)) )"
                                    R"((lambda 16 @1:1-1:2 (params (1 "x" 2)) (captures 0) (notChecked) )"
                                        + printing("(program @1:1-1:2 (local 0 3 @1:1-1:2))") + "))",
                                    "16");
        CHECK_THAT(messagesIn(text), Catch::Matchers::IsEmpty());
    }
}

TEST_CASE("Commands.what_is_allowed")
{
    SECTION("all kinds of arguments and redirects")
    {
        auto const text = statement(withArguments("(string \"\" 3 @1:1-1:2) (list 10 @1:1-1:2) "
                                                  "(pattern @1:1-1:2 (string \"*\" 3 @1:1-1:2)) "
                                                  "(redirect input @1:1-1:2 (string \"i\" 3 @1:1-1:2)) "
                                                  "(redirect output @1:1-1:2 (string \"o\" 3 @1:1-1:2)) "
                                                  "(redirect errorsToOutput @1:1-1:2)"));
        CHECK_THAT(messagesIn(text), Catch::Matchers::IsEmpty());
    }
    SECTION("variables with all characters")
    {
        auto const other = replaced(Variable, "\"A\"", "\"_z9\"");
        CHECK_THAT(messagesIn(statement(printing(joined({ Variable, other, Input, Program })))),
                   Catch::Matchers::IsEmpty());
    }
    SECTION("a command in a lambda in the top-level code of a module")
    {
        auto const text = statement("(lambda 16 @1:1-1:2 (params (0 \"x\" 2)) (captures) (notChecked) "
                                        + printing(Program) + ")",
                                    "16");
        CHECK_THAT(messagesIn(replaced(text, "script", "module")), Catch::Matchers::IsEmpty());
    }
    SECTION("a command in a function of a module")
    {
        auto const text = replaced(readGolden("build"), "script", "module");
        CHECK_THAT(messagesIn(text), Catch::Matchers::IsEmpty());
    }
}

TEST_CASE("Commands.what_a_command_looks_like_after_reading")
{
    auto const tree = fromText(readGolden("build"));
    REQUIRE(tree);
    CHECK_THAT(tree->usedCommands(), Catch::Matchers::RangeEquals(std::vector<std::string> { "head" }));
    auto const& body = tree->expr(std::get<Function>(tree->bindings().front().definition).body);
    auto const& command = std::get<CommandExpr>(body.kind);
    CHECK(body.children.empty());
    CHECK(command.mode == CommandMode::Print);
    CHECK(!command.input);
    REQUIRE(command.variables.size() == 1);
    CHECK(command.variables.front().name == "LANG");
    REQUIRE(command.stages.size() == 2);

    auto const& make = command.stages.front();
    CHECK(make.range == SourceRange { .line = 1, .column = 41, .endLine = 1, .endColumn = 59 });
    auto const& name = tree->expr(std::get<ExternalProgram>(make.runs).name);
    CHECK(std::get<StringExpr>(name.kind).value == "make");
    CHECK(make.arguments.size() == 2);
    REQUIRE(make.redirects.size() == 1);
    CHECK(make.redirects.front().kind == RedirectKind::ErrorsToOutput);
    CHECK(!make.redirects.front().target);

    auto const& head = command.stages.back();
    CHECK(std::get<BuiltinCommand>(head.runs).name == "head");
    REQUIRE(head.redirects.size() == 1);
    CHECK(head.redirects.front().target);
}

TEST_CASE("Commands.operands_stand_in_the_order_of_evaluation")
{
    auto const tree = fromText(readGolden("build"));
    REQUIRE(tree);
    auto const& body = tree->expr(std::get<Function>(tree->bindings().front().definition).body);
    auto columns = std::vector<uint32_t> {};
    std::ranges::transform(operandsOf(std::get<CommandExpr>(body.kind)),
                           std::back_inserter(columns),
                           [&](ExprId id) { return tree->expr(id).range.column; });
    CHECK(columns == std::vector<uint32_t> { 35, 41, 46, 50, 67, 70, 74 });
}

TEST_CASE("Commands.operands_of_a_command_with_all_parts")
{
    // The column of each operand is its place in the order.
    auto const tree = fromText(statement(
        printing(R"((set "A" @1:1-1:2 (string "a" 3 @1:1-1:2)) (input @1:1-1:2 (string "b" 3 @1:2-1:3)) )"
                 R"((program @1:1-1:2 (string "c" 3 @1:3-1:4) (pattern @1:1-1:2 (string "d" 3 @1:4-1:5)) )"
                 R"((string "e" 3 @1:5-1:6) (redirect output @1:1-1:2 (string "f" 3 @1:6-1:7))) )"
                 R"((builtinCommand "grep" @1:1-1:2 (string "g" 3 @1:7-1:8)))")));
    REQUIRE(tree);
    auto const& match = tree->expr(tree->main().statements.front());
    auto columns = std::vector<uint32_t> {};
    std::ranges::transform(operandsOf(std::get<CommandExpr>(tree->expr(match.children.front()).kind)),
                           std::back_inserter(columns),
                           [&](ExprId id) { return tree->expr(id).range.column; });
    CHECK(columns == std::vector<uint32_t> { 1, 2, 3, 4, 5, 6, 7 });
}

TEST_CASE("Commands.the_writer_sorts_used_commands")
{
    auto t = TestTree {};
    t.tree.useCommand("sort");
    t.tree.useCommand("grep");
    t.builtin("z", t.i64, 0);
    auto const written = toText(t.tree);
    INFO(written);
    CHECK(written.contains("(builtin \"z\" (type 0) (arity 0) (generics))\n"
                           "    (command \"grep\")\n"
                           "    (command \"sort\"))"));
}

TEST_CASE("Commands.operands_that_do_not_exist_are_reported")
{
    auto t = TestTree {};
    auto const type = t.result(t.unit, t.error());
    auto const missing = ExprId { 99 };
    auto const command = t.add(
        CommandExpr {
            .mode = CommandMode::Print,
            .variables = {},
            .input = std::nullopt,
            .stages = { { .runs = ExternalProgram { missing },
                          .range = TestTree::Range,
                          .arguments = {},
                          .redirects = {} } },
        },
        type);
    t.main({ command });
    CHECK(t.messages() == Messages { "unknown expression 99" });
}
