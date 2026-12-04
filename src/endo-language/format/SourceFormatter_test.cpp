// SPDX-License-Identifier: Apache-2.0
#include <endo-language/format/FormatConfig.hpp>
#include <endo-language/format/SourceFormatter.hpp>

#include <catch2/catch_test_macros.hpp>

#include <sstream>

using namespace endo::format;

// ============================================================================
// Comment trivia collection
// ============================================================================

TEST_CASE("Lexer.comment_collection_shell", "[format]")
{
    auto lexer = endo::Lexer(std::make_unique<endo::StringSource>("42 # comment"), true);
    while (lexer.currentToken() != endo::Token::EndOfInput)
        lexer.nextToken();

    auto const& comments = lexer.comments();
    REQUIRE(comments.size() == 1);
    CHECK(comments[0].style == endo::CommentStyle::Shell);
    CHECK(comments[0].text == "# comment");
}

TEST_CASE("Lexer.comment_collection_cstyle", "[format]")
{
    auto lexer = endo::Lexer(std::make_unique<endo::StringSource>("42 // comment"), true);
    while (lexer.currentToken() != endo::Token::EndOfInput)
        lexer.nextToken();

    auto const& comments = lexer.comments();
    REQUIRE(comments.size() == 1);
    CHECK(comments[0].style == endo::CommentStyle::CStyle);
    CHECK(comments[0].text == "// comment");
}

TEST_CASE("Lexer.comment_collection_fsharp_block", "[format]")
{
    auto lexer = endo::Lexer(std::make_unique<endo::StringSource>("(* block comment *) 42"), true);
    while (lexer.currentToken() != endo::Token::EndOfInput)
        lexer.nextToken();

    auto const& comments = lexer.comments();
    REQUIRE(comments.size() == 1);
    CHECK(comments[0].style == endo::CommentStyle::FSharp);
    CHECK(comments[0].text == "(* block comment *)");
}

TEST_CASE("Lexer.comment_collection_disabled_by_default", "[format]")
{
    auto lexer = endo::Lexer(std::make_unique<endo::StringSource>("# comment\n42"));
    while (lexer.currentToken() != endo::Token::EndOfInput)
        lexer.nextToken();

    CHECK(lexer.comments().empty());
}

// ============================================================================
// FormatConfig
// ============================================================================

TEST_CASE("FormatConfig.defaults", "[format]")
{
    FormatConfig config;
    CHECK(config.indentWidth == 4);
    CHECK(config.useSpaces == true);
    CHECK(config.maxLineWidth == 100);
    CHECK(config.trailingNewline == true);
    CHECK(config.blankLinesBetweenTopLevel == 1);
    CHECK(config.indentString() == "    ");
}

TEST_CASE("FormatConfig.indentString_tabs", "[format]")
{
    FormatConfig config;
    config.useSpaces = false;
    CHECK(config.indentString() == "\t");
}

// ============================================================================
// SourceFormatter — basic formatting
// ============================================================================

TEST_CASE("SourceFormatter.simple_echo", "[format]")
{
    auto const result = SourceFormatter::format("echo hello world");
    CHECK(result == "echo hello world\n");
}

TEST_CASE("SourceFormatter.shell_command_quoted_program", "[format]")
{
    // A quoted program path round-trips with quotes preserved (would otherwise
    // split into multiple tokens).
    CHECK(SourceFormatter::format("& \"X:/Program Files/tool.exe\" --help")
          == "& \"X:/Program Files/tool.exe\" --help\n");
}

TEST_CASE("SourceFormatter.shell_command_quoted_program_interpolated", "[format]")
{
    CHECK(SourceFormatter::format("& \"$dir/tool.exe\" --help") == "& \"$dir/tool.exe\" --help\n");
}

TEST_CASE("SourceFormatter.let_binding_simple", "[format]")
{
    auto const result = SourceFormatter::format("let x = 42");
    CHECK(result == "let x = 42\n");
}

TEST_CASE("SourceFormatter.let_binding_simple_rhs_stays_inline", "[format]")
{
    auto const result = SourceFormatter::format("let x = 2 + 3 * 4");
    INFO("Result: [" << result << "]");
    CHECK(result.find("let x = ") != std::string::npos);
}

TEST_CASE("SourceFormatter.let_binding_compound_rhs_breaks_after_eq", "[format]")
{
    auto const result = SourceFormatter::format("let r = if true then 42 else 0");
    INFO("Result: [" << result << "]");
    CHECK(result.find("let r =\n") != std::string::npos);
    CHECK(result.find("    if true then 42\n") != std::string::npos);
    CHECK(result.find("    else 0\n") != std::string::npos);
}

TEST_CASE("SourceFormatter.let_binding_compound_rhs_idempotency", "[format]")
{
    const auto* const source = "let r = if true then 42 else 0";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.let_function", "[format]")
{
    auto const result = SourceFormatter::format("let add x y = (x + y)");
    CHECK(result == "let add x y = (x + y)\n");
}

TEST_CASE("SourceFormatter.match_expression", "[format]")
{
    auto const result = SourceFormatter::format(R"(let f x = match x with | 0 -> "zero" | _ -> "other")");
    // Match arms should be on separate lines
    CHECK(result.find("| 0 ->") != std::string::npos);
    CHECK(result.find("| _ ->") != std::string::npos);
}

TEST_CASE("SourceFormatter.comment_preservation", "[format]")
{
    auto const result = SourceFormatter::format("# this is a comment\nlet x = 42");
    INFO("Formatted result: [" << result << "]");
    CHECK(result.find("# this is a comment") != std::string::npos);
    CHECK(result.find("let x = 42") != std::string::npos);
}

TEST_CASE("SourceFormatter.blank_line_between_comments_and_code", "[format]")
{
    auto const result = SourceFormatter::format("# c1\n# c2\n\nlet x = 42");
    INFO("Formatted result: [" << result << "]");
    // The blank line between comments and code should be preserved
    CHECK(result.find("# c2\n\nlet x = 42") != std::string::npos);
}

TEST_CASE("SourceFormatter.trailing_newline", "[format]")
{
    auto const result = SourceFormatter::format("let x = 42");
    CHECK(!result.empty());
    CHECK(result.back() == '\n');
}

TEST_CASE("SourceFormatter.trailing_newline_disabled", "[format]")
{
    FormatConfig config;
    config.trailingNewline = false;
    auto const result = SourceFormatter::format("let x = 42", config);
    CHECK(!result.empty());
    // Should not have trailing newline
    CHECK(result.back() != '\n');
}

TEST_CASE("SourceFormatter.parse_failure_returns_original", "[format]")
{
    const auto* const source = "let let let ???";
    auto const result = SourceFormatter::format(source);
    CHECK(result == source);
}

// ============================================================================
// Idempotency
// ============================================================================

TEST_CASE("SourceFormatter.idempotency_simple", "[format]")
{
    const auto* const source = "let x = 42";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.idempotency_match", "[format]")
{
    const auto* const source = R"(let f x = match x with | 0 -> "zero" | _ -> "other")";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.idempotency_if_expr", "[format]")
{
    const auto* const source = R"(let f x = if x == 0 then "zero" else "nonzero")";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    CHECK(first == second);
}

// ============================================================================
// One-expression-per-line rule
// ============================================================================

// --- IfExpr ---

TEST_CASE("SourceFormatter.if_no_else_simple_inline", "[format]")
{
    // No else branch + simple + fits: stays on one line
    auto const result = SourceFormatter::format("let f x = if x == 0 then 42");
    INFO("Result: [" << result << "]");
    CHECK(result.find("if x == 0 then 42") != std::string::npos);
}

TEST_CASE("SourceFormatter.if_else_never_all_on_one_line", "[format]")
{
    // With else: never put all three expressions on one line
    auto const result = SourceFormatter::format("let f x = if x == 0 then 1 else 2");
    INFO("Result: [" << result << "]");
    // Should NOT have `if ... then ... else ...` on one line
    CHECK(result.find("then 1 else 2") == std::string::npos);
    // Should have compact two-line format
    CHECK(result.find("then 1") != std::string::npos);
    CHECK(result.find("else 2") != std::string::npos);
}

TEST_CASE("SourceFormatter.if_else_compact_two_line", "[format]")
{
    auto const result = SourceFormatter::format(R"(let f x = if x > 0 then "pos" else "neg")");
    INFO("Result: [" << result << "]");
    // Compact two-line: `if cond then thenBody\n    else elseBody`
    CHECK(result.find("then \"pos\"") != std::string::npos);
    CHECK(result.find("else \"neg\"") != std::string::npos);
}

TEST_CASE("SourceFormatter.if_else_compound_then_multiline", "[format]")
{
    // Compound then branch forces multi-line
    auto const result = SourceFormatter::format(
        R"(let f x = if x > 0 then (match x with | 1 -> "one" | _ -> "other") else "neg")");
    INFO("Result: [" << result << "]");
    // Should use multi-line format with indented branches
    CHECK(result.find("then\n") != std::string::npos);
    CHECK(result.find("else\n") != std::string::npos);
}

TEST_CASE("SourceFormatter.if_else_compound_else_multiline", "[format]")
{
    // Compound else branch forces multi-line (symmetry)
    auto const result = SourceFormatter::format(
        R"(let f x = if x > 0 then "pos" else (match x with | 0 -> "zero" | _ -> "neg"))");
    INFO("Result: [" << result << "]");
    CHECK(result.find("then\n") != std::string::npos);
    CHECK(result.find("else\n") != std::string::npos);
}

TEST_CASE("SourceFormatter.if_elif_chain", "[format]")
{
    auto const result =
        SourceFormatter::format(R"(let f x = if x > 0 then "pos" elif x == 0 then "zero" else "neg")");
    INFO("Result: [" << result << "]");
    // elif should appear aligned with if
    CHECK(result.find("elif") != std::string::npos);
    CHECK(result.find("else if") == std::string::npos);
}

TEST_CASE("SourceFormatter.if_else_if_reformats_to_elif", "[format]")
{
    // `else if` input should be reformatted to `elif` in output
    auto const result =
        SourceFormatter::format(R"(let f x = if x > 0 then "pos" else if x == 0 then "zero" else "neg")");
    INFO("Result: [" << result << "]");
    CHECK(result.find("elif") != std::string::npos);
    CHECK(result.find("else if") == std::string::npos);
}

TEST_CASE("SourceFormatter.elif_chain_idempotency", "[format]")
{
    const auto* const source = R"(let f x = if x > 0 then "pos" elif x == 0 then "zero" else "neg")";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.if_else_idempotency", "[format]")
{
    const auto* const source = R"(let f x = if x == 0 then "zero" else "nonzero")";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.if_else_compound_idempotency", "[format]")
{
    const auto* const source =
        R"(let f x = if x > 0 then (match x with | 1 -> "one" | _ -> "other") else "neg")";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

// --- MatchExpr ---

TEST_CASE("SourceFormatter.match_simple_arm_inline", "[format]")
{
    // Simple body stays inline
    auto const result = SourceFormatter::format(R"(let f x = match x with | 0 -> "zero" | _ -> "other")");
    INFO("Result: [" << result << "]");
    CHECK(result.find("| 0 -> \"zero\"") != std::string::npos);
    CHECK(result.find("| _ -> \"other\"") != std::string::npos);
}

TEST_CASE("SourceFormatter.match_compound_arm_body_multiline", "[format]")
{
    // Compound arm body gets indented on next line
    auto const result =
        SourceFormatter::format("let f x = match x with | 0 -> (if true then 1 else 2) | _ -> 3");
    INFO("Result: [" << result << "]");
    // The compound arm body should be indented after `->`
    CHECK(result.find("| 0 ->\n") != std::string::npos);
    CHECK(result.find("| _ -> 3") != std::string::npos);
}

TEST_CASE("SourceFormatter.match_compound_idempotency", "[format]")
{
    const auto* const source = "let f x = match x with | 0 -> (if true then 1 else 2) | _ -> 3";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.match_pipeline_arm_inline", "[format]")
{
    // Pipeline in match arm that fits within maxLineWidth stays inline
    auto const result = SourceFormatter::format(
        "let f x = match x with | xs -> xs |> map (fun x -> x + 1) |> filter (fun x -> x > 0) |> sum");
    INFO("Result: [" << result << "]");
    CHECK(result.find("| xs -> xs |> map") != std::string::npos);
}

TEST_CASE("SourceFormatter.match_pipeline_arm_wraps_when_exceeds_width", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 40;
    auto const result = SourceFormatter::format(
        "let f x = match x with | xs -> xs |> map (fun x -> x + 1) |> filter (fun x -> x > 0) |> sum",
        config);
    INFO("Result: [" << result << "]");
    CHECK(result.find("| xs ->\n") != std::string::npos);
}

TEST_CASE("SourceFormatter.match_pipeline_arm_idempotency", "[format]")
{
    const auto* const source =
        "let f x = match x with | xs -> xs |> map (fun x -> x + 1) |> filter (fun x -> x > 0) |> sum";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.match_simple_if_arm_inline", "[format]")
{
    auto const result = SourceFormatter::format("let f x = match x with | 0 -> if true then 1 | _ -> 2");
    INFO("Result: [" << result << "]");
    CHECK(result.find("| 0 -> if true then 1") != std::string::npos);
}

// --- LambdaExpr ---

TEST_CASE("SourceFormatter.lambda_pipeline_body_inline", "[format]")
{
    // Pipeline body that fits within maxLineWidth stays inline — lambdas simplified to placeholders
    // Note: outer lambda `fun xs ->` keeps long form (multi-char param), inner `fun x ->` simplified
    auto const result = SourceFormatter::format(
        "let f = fun xs -> xs |> map (fun x -> x + 1) |> filter (fun x -> x > 0) |> sum");
    INFO("Result: [" << result << "]");
    CHECK(result.find("fun xs -> xs |> map (_ + 1) |> filter (_ > 0) |> sum") != std::string::npos);
}

TEST_CASE("SourceFormatter.lambda_pipeline_body_wraps_when_exceeds_width", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 40;
    auto const result = SourceFormatter::format(
        "let f = fun xs -> xs |> map (fun x -> x + 1) |> filter (fun x -> x > 0) |> sum", config);
    INFO("Result: [" << result << "]");
    CHECK(result.find("fun xs ->\n") != std::string::npos);
}

// --- TryWithExpr ---

TEST_CASE("SourceFormatter.try_with_simple_inline", "[format]")
{
    auto const result = SourceFormatter::format("let f x = try x? with | Error e -> 0");
    INFO("Result: [" << result << "]");
    CHECK(result.find("try x? with") != std::string::npos);
    CHECK(result.find("| Error e -> 0") != std::string::npos);
}

TEST_CASE("SourceFormatter.try_with_compound_body_multiline", "[format]")
{
    auto const result =
        SourceFormatter::format("let f x = try (match x with | Some v -> v | None -> 0) with | Error e -> 0");
    INFO("Result: [" << result << "]");
    CHECK(result.find("try\n") != std::string::npos);
    CHECK(result.find("with\n") != std::string::npos);
}

TEST_CASE("SourceFormatter.try_with_compound_handler_multiline", "[format]")
{
    auto const result =
        SourceFormatter::format("let f x = try x? with | Error e -> (if e == 0 then 1 else 2)");
    INFO("Result: [" << result << "]");
    CHECK(result.find("| Error e ->\n") != std::string::npos);
}

TEST_CASE("SourceFormatter.try_with_idempotency", "[format]")
{
    const auto* const source = "let f x = try (match x with | Some v -> v | None -> 0) with | Error e -> 0";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.try_with_pipeline_handler_inline", "[format]")
{
    // Pipeline in try-with handler that fits stays inline
    auto const result =
        SourceFormatter::format("let f x = try x? with | Error e -> e |> toString |> print |> ignore");
    INFO("Result: [" << result << "]");
    CHECK(result.find("| Error e -> e |> toString") != std::string::npos);
}

TEST_CASE("SourceFormatter.try_with_pipeline_handler_wraps_when_exceeds_width", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 40;
    auto const result = SourceFormatter::format(
        "let f x = try x? with | Error e -> e |> toString |> print |> ignore", config);
    INFO("Result: [" << result << "]");
    // Pipeline wraps, but short source "e" keeps first |> inline
    CHECK(result.find("e |> toString\n") != std::string::npos);
    CHECK(result.find("|> print\n") != std::string::npos);
    CHECK(result.find("|> ignore\n") != std::string::npos);
}

// --- TryFinallyExpr ---

TEST_CASE("SourceFormatter.try_finally_simple_compact", "[format]")
{
    auto const result = SourceFormatter::format("let f x = try x finally 0");
    INFO("Result: [" << result << "]");
    CHECK(result.find("try x") != std::string::npos);
    CHECK(result.find("finally 0") != std::string::npos);
    // Should NOT be all on one line
    CHECK(result.find("try x finally 0") == std::string::npos);
}

TEST_CASE("SourceFormatter.try_finally_compound_multiline", "[format]")
{
    auto const result = SourceFormatter::format("let f x = try (if x > 0 then 1 else 2) finally 0");
    INFO("Result: [" << result << "]");
    CHECK(result.find("try\n") != std::string::npos);
    CHECK(result.find("finally\n") != std::string::npos);
}

TEST_CASE("SourceFormatter.try_finally_idempotency", "[format]")
{
    const auto* const source = "let f x = try x finally 0";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

// --- LambdaExpr ---

TEST_CASE("SourceFormatter.lambda_simple_inline", "[format]")
{
    auto const result = SourceFormatter::format("let f = fun x -> (x + 1)");
    INFO("Result: [" << result << "]");
    CHECK(result.find("(_ + 1)") != std::string::npos);
}

TEST_CASE("SourceFormatter.lambda_compound_body_multiline", "[format]")
{
    auto const result =
        SourceFormatter::format(R"(let f = fun x -> (match x with | 0 -> "zero" | _ -> "other"))");
    INFO("Result: [" << result << "]");
    CHECK(result.find("fun x ->\n") != std::string::npos);
}

TEST_CASE("SourceFormatter.lambda_idempotency", "[format]")
{
    const auto* const source = R"(let f = fun x -> (match x with | 0 -> "zero" | _ -> "other"))";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

// --- Lambda-to-placeholder simplification ---

TEST_CASE("SourceFormatter.lambda_to_placeholder_binary", "[format]")
{
    auto const result = SourceFormatter::format("let f = fun x -> x + 1");
    INFO("Result: [" << result << "]");
    CHECK(result == "let f = _ + 1\n");
}

TEST_CASE("SourceFormatter.lambda_to_placeholder_same_param_twice", "[format]")
{
    auto const result = SourceFormatter::format("let f = fun x -> x * x");
    INFO("Result: [" << result << "]");
    CHECK(result == "let f = _ * _\n");
}

TEST_CASE("SourceFormatter.lambda_to_placeholder_field_access", "[format]")
{
    auto const result = SourceFormatter::format("let f = fun x -> x.name");
    INFO("Result: [" << result << "]");
    CHECK(result == "let f = _.name\n");
}

TEST_CASE("SourceFormatter.lambda_to_placeholder_comparison", "[format]")
{
    auto const result = SourceFormatter::format("let f = fun x -> x > 0");
    INFO("Result: [" << result << "]");
    CHECK(result == "let f = _ > 0\n");
}

TEST_CASE("SourceFormatter.lambda_to_placeholder_idempotency", "[format]")
{
    const auto* const source = "let f = fun x -> x + 1";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.lambda_to_placeholder_in_pipeline", "[format]")
{
    auto const result =
        SourceFormatter::format("let r = data |> map (fun x -> x + 1) |> filter (fun x -> x > 5)");
    INFO("Result: [" << result << "]");
    CHECK(result.find("map (_ + 1)") != std::string::npos);
    CHECK(result.find("filter (_ > 5)") != std::string::npos);
}

TEST_CASE("SourceFormatter.lambda_no_simplify_unused_param", "[format]")
{
    auto const result = SourceFormatter::format("let f = fun x -> 42");
    INFO("Result: [" << result << "]");
    CHECK(result.find("fun x -> 42") != std::string::npos);
}

TEST_CASE("SourceFormatter.lambda_no_simplify_multi_param", "[format]")
{
    auto const result = SourceFormatter::format("let f = fun a b -> a + b");
    INFO("Result: [" << result << "]");
    CHECK(result.find("fun a b -> a + b") != std::string::npos);
}

TEST_CASE("SourceFormatter.lambda_no_simplify_typed_param", "[format]")
{
    auto const result = SourceFormatter::format("let f = fun (x: int) -> x + 1");
    INFO("Result: [" << result << "]");
    CHECK(result.find("fun (x: int) -> x + 1") != std::string::npos);
}

TEST_CASE("SourceFormatter.lambda_no_simplify_compound_body", "[format]")
{
    auto const result =
        SourceFormatter::format(R"(let f = fun x -> (match x with | 0 -> "zero" | _ -> "other"))");
    INFO("Result: [" << result << "]");
    CHECK(result.find("fun x ->") != std::string::npos);
}

TEST_CASE("SourceFormatter.lambda_no_simplify_multi_char_param_name", "[format]")
{
    auto const result = SourceFormatter::format("let f = fun item -> item + 1");
    INFO("Result: [" << result << "]");
    CHECK(result.find("fun item -> item + 1") != std::string::npos);
}

TEST_CASE("SourceFormatter.lambda_no_simplify_multi_char_param_name_multiply", "[format]")
{
    auto const result = SourceFormatter::format("let f = fun value -> value * 2");
    INFO("Result: [" << result << "]");
    CHECK(result.find("fun value -> value * 2") != std::string::npos);
}

TEST_CASE("SourceFormatter.lambda_no_simplify_two_char_param_name", "[format]")
{
    auto const result = SourceFormatter::format("let f = fun xs -> xs > 0");
    INFO("Result: [" << result << "]");
    CHECK(result.find("fun xs -> xs > 0") != std::string::npos);
}

TEST_CASE("SourceFormatter.lambda_no_simplify_multi_char_in_pipeline", "[format]")
{
    auto const result =
        SourceFormatter::format("let r = data |> map (fun item -> item + 1) |> filter (fun val -> val > 5)");
    INFO("Result: [" << result << "]");
    CHECK(result.find("map (fun item -> item + 1)") != std::string::npos);
    CHECK(result.find("filter (fun val -> val > 5)") != std::string::npos);
}

// --- LetInExpr ---

TEST_CASE("SourceFormatter.let_in_simple_inline", "[format]")
{
    auto const result = SourceFormatter::format("let f x = let y = 5 in (x + y)");
    INFO("Result: [" << result << "]");
    CHECK(result.find("let y = 5 in (x + y)") != std::string::npos);
}

TEST_CASE("SourceFormatter.let_in_compound_body_multiline", "[format]")
{
    auto const result =
        SourceFormatter::format(R"(let f x = let y = 5 in (match y with | 0 -> "zero" | _ -> "other"))");
    INFO("Result: [" << result << "]");
    // `in` stays on same line as value, body indented on next line
    CHECK(result.find("= 5 in") != std::string::npos);
    CHECK(result.find("in\n") != std::string::npos);
}

TEST_CASE("SourceFormatter.let_in_idempotency", "[format]")
{
    const auto* const source = R"(let f x = let y = 5 in (match y with | 0 -> "zero" | _ -> "other"))";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

// --- ForInStmt / WhileStmt leading comments ---

TEST_CASE("SourceFormatter.for_in_preserves_leading_comments", "[format]")
{
    const auto* const source = "# header comment\n\nfor x in [1; 2] do\n    print x";
    auto const result = SourceFormatter::format(source);
    INFO("Result: [" << result << "]");
    // Comment must appear before the for loop, not inside
    auto const commentPos = result.find("# header comment");
    auto const forPos = result.find("for x in");
    REQUIRE(commentPos != std::string::npos);
    REQUIRE(forPos != std::string::npos);
    CHECK(commentPos < forPos);
}

TEST_CASE("SourceFormatter.for_in_leading_comments_idempotency", "[format]")
{
    const auto* const source = "# header\n\nfor x in [1; 2] do\n    print x";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.while_preserves_leading_comments", "[format]")
{
    const auto* const source = "# header comment\n\nwhile true do\n    print 1";
    auto const result = SourceFormatter::format(source);
    INFO("Result: [" << result << "]");
    auto const commentPos = result.find("# header comment");
    auto const whilePos = result.find("while");
    REQUIRE(commentPos != std::string::npos);
    REQUIRE(whilePos != std::string::npos);
    CHECK(commentPos < whilePos);
}

TEST_CASE("SourceFormatter.while_leading_comments_idempotency", "[format]")
{
    const auto* const source = "# header\n\nwhile true do\n    print 1";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

// --- ForInStmt / WhileStmt dangling body comments ---

TEST_CASE("SourceFormatter.for_in_preserves_body_trailing_comment", "[format]")
{
    const auto* const source = "for x in [1; 2] do\n    print x\n    # end of body";
    auto const result = SourceFormatter::format(source);
    INFO("Result: [" << result << "]");
    // Comment must appear inside the loop body (indented under do)
    auto const commentPos = result.find("# end of body");
    auto const printPos = result.find("print x");
    REQUIRE(commentPos != std::string::npos);
    REQUIRE(printPos != std::string::npos);
    CHECK(printPos < commentPos);
}

TEST_CASE("SourceFormatter.for_in_body_trailing_comment_idempotency", "[format]")
{
    const auto* const source = "for x in [1; 2] do\n    print x\n    # end of body";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.while_preserves_body_trailing_comment", "[format]")
{
    const auto* const source = "while true do\n    print 1\n    # end of body";
    auto const result = SourceFormatter::format(source);
    INFO("Result: [" << result << "]");
    auto const commentPos = result.find("# end of body");
    auto const printPos = result.find("print 1");
    REQUIRE(commentPos != std::string::npos);
    REQUIRE(printPos != std::string::npos);
    CHECK(printPos < commentPos);
}

TEST_CASE("SourceFormatter.while_body_trailing_comment_idempotency", "[format]")
{
    const auto* const source = "while true do\n    print 1\n    # end of body";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

// --- LetBindingStmt leading comments ---

TEST_CASE("SourceFormatter.let_binding_preserves_leading_comments", "[format]")
{
    const auto* const source = "# header comment\n\nlet xs = 1..5";
    auto const result = SourceFormatter::format(source);
    INFO("Result: [" << result << "]");
    // Comment must appear before the let binding, not after
    auto const commentPos = result.find("# header comment");
    auto const letPos = result.find("let xs");
    REQUIRE(commentPos != std::string::npos);
    REQUIRE(letPos != std::string::npos);
    CHECK(commentPos < letPos);
}

TEST_CASE("SourceFormatter.let_binding_leading_comments_idempotency", "[format]")
{
    const auto* const source = "# header comment\n\nlet xs = 1..5";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

// ============================================================================
// Blank line grouping — consecutive expressions should not be separated
// ============================================================================

TEST_CASE("SourceFormatter.no_blank_line_between_consecutive_expressions", "[format]")
{
    // Consecutive expression statements (calls) should NOT get blank lines
    auto const result = SourceFormatter::format("print 1\nprint 2\nprint 3");
    INFO("Result: [" << result << "]");
    CHECK(result.find("print 1\nprint 2\nprint 3") != std::string::npos);
}

TEST_CASE("SourceFormatter.no_blank_line_between_shell_commands", "[format]")
{
    // Consecutive shell commands should NOT get blank lines
    auto const result = SourceFormatter::format("echo hello\necho world");
    INFO("Result: [" << result << "]");
    CHECK(result.find("echo hello\necho world") != std::string::npos);
}

TEST_CASE("SourceFormatter.blank_line_between_let_and_expression", "[format]")
{
    // A let binding followed by an expression should get a blank line
    auto const result = SourceFormatter::format("let x = 42\nprint x");
    INFO("Result: [" << result << "]");
    CHECK(result.find("let x = 42\n\nprint x") != std::string::npos);
}

TEST_CASE("SourceFormatter.blank_line_between_expression_and_let", "[format]")
{
    // An expression followed by a let binding should get a blank line
    auto const result = SourceFormatter::format("print 1\nlet x = 42");
    INFO("Result: [" << result << "]");
    CHECK(result.find("print 1\n\nlet x = 42") != std::string::npos);
}

TEST_CASE("SourceFormatter.consecutive_lets_stay_grouped", "[format]")
{
    // Single-line bindings the author wrote adjacently keep their grouping, so a run of
    // related aliases or exports is not spread apart.
    auto const result = SourceFormatter::format("let x = 1\nlet y = 2");
    INFO("Result: [" << result << "]");
    CHECK(result.find("let x = 1\nlet y = 2") != std::string::npos);
    CHECK(result.find("let x = 1\n\nlet y = 2") == std::string::npos);
}

TEST_CASE("SourceFormatter.let_groups_separated_by_authored_blank_line", "[format]")
{
    // A blank line the author wrote is what separates one group from the next.
    auto const result = SourceFormatter::format("let a = 1\nlet b = 2\n\nlet c = 3\nlet d = 4");
    INFO("Result: [" << result << "]");
    CHECK(result.find("let a = 1\nlet b = 2") != std::string::npos);
    CHECK(result.find("let b = 2\n\nlet c = 3") != std::string::npos);
    CHECK(result.find("let c = 3\nlet d = 4") != std::string::npos);
}

TEST_CASE("SourceFormatter.multiline_let_is_isolated", "[format]")
{
    // A binding whose body breaks onto its own line gets a group to itself — blank lines
    // above *and* below — even though the author wrote all three flush together.
    auto const result = SourceFormatter::format("let a = 1\nlet r = if true then 42 else 0\nlet b = 2");
    INFO("Result: [" << result << "]");
    CHECK(result.find("let a = 1\n\nlet r =") != std::string::npos);
    CHECK(result.find("else 0\n\nlet b = 2") != std::string::npos);
}

TEST_CASE("SourceFormatter.let_grouping_idempotency", "[format]")
{
    const auto* const source = "let a = 1\nlet b = 2\n\nlet r = if true then 42 else 0\nlet c = 3";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.let_grouping_only_at_top_level", "[format]")
{
    // Nested bindings are governed by the author's own spacing, not by the top-level
    // grouping rule; this simply must not crash or insert stray blank lines.
    auto const result = SourceFormatter::format("let f () =\n    let a = 1\n    let b = 2\n    a + b");
    INFO("Result: [" << result << "]");
    CHECK(result.find("let a = 1\n    let b = 2") != std::string::npos);
}

TEST_CASE("SourceFormatter.consecutive_expressions_idempotency", "[format]")
{
    const auto* const source = "print 1\nprint 2\nprint 3";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.mixed_expressions_and_lets_idempotency", "[format]")
{
    const auto* const source = "let x = 1\nprint x\nprint x\nlet y = 2";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.comment_collection_between_lines", "[format]")
{
    // Verify that a comment on its own line is NOT classified as trailing
    auto lexer1 = endo::Lexer(std::make_unique<endo::StringSource>("print 1\n# between\nprint 2"), true);
    while (lexer1.currentToken() != endo::Token::EndOfInput)
        lexer1.nextToken();
    auto const& c1 = lexer1.comments();
    REQUIRE(c1.size() == 1);
    INFO("Comment: text=[" << c1[0].text << "] line=" << c1[0].location.begin.line
                           << " isTrailing=" << c1[0].isTrailing);
    CHECK(c1[0].text == "# between");
    CHECK(c1[0].isTrailing == false);

    auto lexer2 = endo::Lexer(std::make_unique<endo::StringSource>("echo hello\n# middle\necho world"), true);
    while (lexer2.currentToken() != endo::Token::EndOfInput)
        lexer2.nextToken();
    auto const& c2 = lexer2.comments();
    REQUIRE(c2.size() == 1);
    INFO("Comment: text=[" << c2[0].text << "] line=" << c2[0].location.begin.line
                           << " isTrailing=" << c2[0].isTrailing);
    CHECK(c2[0].text == "# middle");
    CHECK(c2[0].isTrailing == false);
}

TEST_CASE("SourceFormatter.comment_between_expressions", "[format]")
{
    // A comment between two expression statements should stay on its own line
    auto const result = SourceFormatter::format("print 1\n# between\nprint 2");
    INFO("Result: [" << result << "]");
    CHECK(result.find("print 1\n# between\nprint 2") != std::string::npos);
}

TEST_CASE("SourceFormatter.comment_between_expressions_idempotency", "[format]")
{
    const auto* const source = "print 1\n# between\nprint 2";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.comment_between_shell_commands", "[format]")
{
    // A comment between two shell commands should stay on its own line
    auto const result = SourceFormatter::format("echo hello\n# middle\necho world");
    INFO("Result: [" << result << "]");
    CHECK(result.find("echo hello\n# middle\necho world") != std::string::npos);
}

TEST_CASE("SourceFormatter.comment_between_let_and_expression", "[format]")
{
    // A comment between a let binding and an expression should be preserved
    auto const result = SourceFormatter::format("let x = 42\n# comment\nprint x");
    INFO("Result: [" << result << "]");
    CHECK(result.find("# comment") != std::string::npos);
    auto const commentPos = result.find("# comment");
    auto const letPos = result.find("let x = 42");
    auto const printPos = result.find("print x");
    REQUIRE(commentPos != std::string::npos);
    REQUIRE(letPos != std::string::npos);
    REQUIRE(printPos != std::string::npos);
    CHECK(letPos < commentPos);
    CHECK(commentPos < printPos);
}

TEST_CASE("SourceFormatter.comment_preserves_unicode", "[format]")
{
    // Em-dash (U+2014) must survive round-trip through lexer comment collection
    auto const result = SourceFormatter::format("# description: A \xe2\x80\x94 B\nlet x = 42");
    INFO("Result: [" << result << "]");
    CHECK(result.find("A \xe2\x80\x94 B") != std::string::npos);
}

// ============================================================================
// User-authored blank line preservation
// ============================================================================

TEST_CASE("SourceFormatter.preserve_blank_line_between_print_calls", "[format]")
{
    auto const result = SourceFormatter::format("print 1\n\nprint 2");
    INFO("Result: [" << result << "]");
    CHECK(result.find("print 1\n\nprint 2") != std::string::npos);
}

TEST_CASE("SourceFormatter.no_blank_line_when_user_omitted", "[format]")
{
    auto const result = SourceFormatter::format("print 1\nprint 2");
    INFO("Result: [" << result << "]");
    CHECK(result.find("print 1\nprint 2") != std::string::npos);
    // Must NOT have a blank line inserted
    CHECK(result.find("print 1\n\nprint 2") == std::string::npos);
}

TEST_CASE("SourceFormatter.normalize_multiple_blank_lines_to_one", "[format]")
{
    auto const result = SourceFormatter::format("print 1\n\n\n\nprint 2");
    INFO("Result: [" << result << "]");
    // Should have exactly one blank line, not multiple
    CHECK(result.find("print 1\n\nprint 2") != std::string::npos);
    CHECK(result.find("print 1\n\n\nprint 2") == std::string::npos);
}

TEST_CASE("SourceFormatter.preserve_blank_line_between_shell_commands", "[format]")
{
    auto const result = SourceFormatter::format("echo hello\n\necho world");
    INFO("Result: [" << result << "]");
    CHECK(result.find("echo hello\n\necho world") != std::string::npos);
}

TEST_CASE("SourceFormatter.blank_line_preserved_at_nested_indent", "[format]")
{
    auto const result = SourceFormatter::format("while true do\n    print 1\n\n    print 2");
    INFO("Result: [" << result << "]");
    // Inside the while body, the blank line should be preserved
    CHECK(result.find("print 1\n\n") != std::string::npos);
    CHECK(result.find("print 2") != std::string::npos);
}

TEST_CASE("SourceFormatter.blank_line_preserved_inside_for_loop", "[format]")
{
    auto const result = SourceFormatter::format("for x in [1; 2; 3] do\n    print 1\n\n    print 2");
    INFO("Result: [" << result << "]");
    CHECK(result.find("print 1\n\n") != std::string::npos);
    CHECK(result.find("print 2") != std::string::npos);
}

TEST_CASE("SourceFormatter.declaration_heuristic_still_adds_blank_line", "[format]")
{
    // Even without a user blank line, the declaration heuristic adds one at top level
    auto const result = SourceFormatter::format("let x = 1\nprint x");
    INFO("Result: [" << result << "]");
    CHECK(result.find("let x = 1\n\nprint x") != std::string::npos);
}

TEST_CASE("SourceFormatter.user_blank_line_combined_with_heuristic", "[format]")
{
    // User blank line + declaration heuristic should produce exactly one blank line
    auto const result = SourceFormatter::format("let x = 1\n\nprint x");
    INFO("Result: [" << result << "]");
    CHECK(result.find("let x = 1\n\nprint x") != std::string::npos);
    // Must not double the blank line
    CHECK(result.find("let x = 1\n\n\nprint x") == std::string::npos);
}

TEST_CASE("SourceFormatter.blank_line_preservation_idempotency", "[format]")
{
    const auto* const source = "print 1\n\nprint 2\nprint 3";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.multiple_blank_lines_normalization_idempotency", "[format]")
{
    const auto* const source = "print 1\n\n\n\nprint 2";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.nested_blank_line_idempotency", "[format]")
{
    const auto* const source = "while true do\n    print 1\n\n    print 2";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.blank_line_with_comment_no_duplication", "[format]")
{
    auto const result = SourceFormatter::format("print 1\n\n# comment\nprint 2");
    INFO("Result: [" << result << "]");
    // Should not produce triple newlines
    CHECK(result.find("\n\n\n") == std::string::npos);
    CHECK(result.find("# comment") != std::string::npos);
}

TEST_CASE("SourceFormatter.mixed_blank_and_no_blank_groups", "[format]")
{
    auto const result = SourceFormatter::format("print 1\nprint 2\n\nprint 3\nprint 4");
    INFO("Result: [" << result << "]");
    // No blank line between 1 and 2
    CHECK(result.find("print 1\nprint 2") != std::string::npos);
    // Blank line between 2 and 3
    CHECK(result.find("print 2\n\nprint 3") != std::string::npos);
    // No blank line between 3 and 4
    CHECK(result.find("print 3\nprint 4") != std::string::npos);
}

TEST_CASE("SourceFormatter.mixed_blank_groups_idempotency", "[format]")
{
    const auto* const source = "print 1\nprint 2\n\nprint 3\nprint 4";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.string_escape_newline", "[format]")
{
    auto const result = SourceFormatter::format(R"(let s = "hello\nworld")");
    CHECK(result.find("\"hello\\nworld\"") != std::string::npos);
}

TEST_CASE("SourceFormatter.string_escape_tab", "[format]")
{
    auto const result = SourceFormatter::format(R"(let s = "col1\tcol2")");
    CHECK(result.find("\"col1\\tcol2\"") != std::string::npos);
}

TEST_CASE("SourceFormatter.string_escape_backslash", "[format]")
{
    auto const result = SourceFormatter::format(R"(let s = "path\\to\\file")");
    CHECK(result.find("\"path\\\\to\\\\file\"") != std::string::npos);
}

TEST_CASE("SourceFormatter.string_escape_idempotency", "[format]")
{
    const auto* const source = R"(let s = "line1\nline2\ttab")";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

// ============================================================================
// List wrapping
// ============================================================================

TEST_CASE("SourceFormatter.list_short_stays_inline", "[format]")
{
    auto const result = SourceFormatter::format("let x = [1; 2; 3]");
    INFO("Result: [" << result << "]");
    CHECK(result == "let x = [1; 2; 3]\n");
}

TEST_CASE("SourceFormatter.list_empty_stays_inline", "[format]")
{
    auto const result = SourceFormatter::format("let x = []");
    INFO("Result: [" << result << "]");
    CHECK(result == "let x = []\n");
}

TEST_CASE("SourceFormatter.list_single_element_stays_inline", "[format]")
{
    auto const result = SourceFormatter::format("let x = [42]");
    INFO("Result: [" << result << "]");
    CHECK(result == "let x = [42]\n");
}

TEST_CASE("SourceFormatter.list_long_wraps", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 40;
    auto const result = SourceFormatter::format("let data = [1; 2; 3; 4; 5; 6; 7; 8; 9; 10; 11; 12]", config);
    INFO("Result: [" << result << "]");
    // Opening bracket stays on the = line, closing bracket aligns with let
    CHECK(result.find("= [\n") != std::string::npos);
    CHECK(result.find("\n]\n") != std::string::npos);
    // No line should exceed maxLineWidth
    std::istringstream stream(result);
    std::string line;
    while (std::getline(stream, line))
        CHECK(line.size() <= 40);
}

TEST_CASE("SourceFormatter.list_wrapping_idempotency", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 40;
    const auto* const source = "let data = [1; 2; 3; 4; 5; 6; 7; 8; 9; 10; 11; 12]";
    auto const first = SourceFormatter::format(source, config);
    auto const second = SourceFormatter::format(first, config);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.list_long_wraps_bracket_on_eq_line", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 40;
    auto const result =
        SourceFormatter::format(R"(let opts = ["aa"; "bb"; "cc"; "dd"; "ee"; "ff"; "gg"])", config);
    INFO("Result: [" << result << "]");
    // Opening bracket on same line as =, closing bracket aligned with let
    CHECK(result.starts_with("let opts = [\n"));
    CHECK(result.find("\n]\n") != std::string::npos);
    // Must NOT have the old pattern: break after = with indented [
    CHECK(result.find("=\n") == std::string::npos);
}

// ============================================================================
// Tuple wrapping
// ============================================================================

TEST_CASE("SourceFormatter.tuple_short_stays_inline", "[format]")
{
    auto const result = SourceFormatter::format("let t = (1, 2, 3)");
    INFO("Result: [" << result << "]");
    CHECK(result == "let t = (1, 2, 3)\n");
}

TEST_CASE("SourceFormatter.tuple_long_wraps", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 30;
    auto const result = SourceFormatter::format(R"(let t = ("hello", "world", "testing", "wrap"))", config);
    INFO("Result: [" << result << "]");
    CHECK(result.find("(\n") != std::string::npos);
    // Closing paren on its own line (possibly indented from let binding context)
    CHECK(result.find(')') != std::string::npos);
}

TEST_CASE("SourceFormatter.tuple_wrapping_idempotency", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 30;
    const auto* const source = R"(let t = ("hello", "world", "testing", "wrap"))";
    auto const first = SourceFormatter::format(source, config);
    auto const second = SourceFormatter::format(first, config);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

// ============================================================================
// Pipeline wrapping
// ============================================================================

TEST_CASE("SourceFormatter.pipeline_single_inline", "[format]")
{
    auto const result = SourceFormatter::format("let x = data |> List.sum");
    INFO("Result: [" << result << "]");
    CHECK(result == "let x = data |> List.sum\n");
}

TEST_CASE("SourceFormatter.pipeline_chain_fits_inline", "[format]")
{
    // Multi-stage pipeline that fits within maxLineWidth stays on one line
    auto const result = SourceFormatter::format("let x = data |> List.filter (fun x -> x > 5) |> List.sum");
    INFO("Result: [" << result << "]");
    CHECK(result == "let x = data |> List.filter (_ > 5) |> List.sum\n");
}

TEST_CASE("SourceFormatter.pipeline_chain_fits_inline_idempotency", "[format]")
{
    const auto* const source = "let x = data |> List.filter (fun x -> x > 5) |> List.sum";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.pipeline_chain_wraps_when_exceeds_width", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 40;
    auto const result =
        SourceFormatter::format("let x = data |> List.filter (fun x -> x > 5) |> List.sum", config);
    INFO("Result: [" << result << "]");
    CHECK(result.find("|> List.filter") != std::string::npos);
    CHECK(result.find("|> List.sum") != std::string::npos);
}

TEST_CASE("SourceFormatter.pipeline_chain_wraps_when_exceeds_width_idempotency", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 40;
    const auto* const source = "let x = data |> List.filter (fun x -> x > 5) |> List.sum";
    auto const first = SourceFormatter::format(source, config);
    auto const second = SourceFormatter::format(first, config);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.pipeline_single_long_wraps", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 30;
    auto const result = SourceFormatter::format(
        "let x = some_very_long_variable_name |> some_very_long_function_name", config);
    INFO("Result: [" << result << "]");
    // Single pipe that exceeds width should wrap
    CHECK(result.find("|> some_very_long_function_name") != std::string::npos);
}

TEST_CASE("SourceFormatter.pipeline_single_long_wrapping_idempotency", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 30;
    const auto* const source = "let x = some_very_long_variable_name |> some_very_long_function_name";
    auto const first = SourceFormatter::format(source, config);
    auto const second = SourceFormatter::format(first, config);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.pipeline_short_source_keeps_first_inline", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 30;
    auto const result = SourceFormatter::format("let f raw = raw |> split x |> filter g |> sum", config);
    INFO("Result: [" << result << "]");
    // "raw" (3 chars) <= maxLineWidth/3 (10), so first |> stays on same line
    CHECK(result.find("raw |> split x\n") != std::string::npos);
    CHECK(result.find("|> filter g\n") != std::string::npos);
    CHECK(result.find("|> sum\n") != std::string::npos);
}

TEST_CASE("SourceFormatter.pipeline_short_source_keeps_first_inline_idempotency", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 30;
    const auto* const source = "let f raw = raw |> split x |> filter g |> sum";
    auto const first = SourceFormatter::format(source, config);
    auto const second = SourceFormatter::format(first, config);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.pipeline_long_source_wraps_all", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 40;
    auto const result =
        SourceFormatter::format("let x = some_long_source_name |> filter g |> map h |> sum", config);
    INFO("Result: [" << result << "]");
    // "some_long_source_name" (21 chars) > maxLineWidth/3 (13), so source gets its own line
    CHECK(result.find("some_long_source_name\n") != std::string::npos);
    CHECK(result.find("|> filter g\n") != std::string::npos);
}

TEST_CASE("SourceFormatter.pipeline_long_source_wraps_all_idempotency", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 40;
    const auto* const source = "let x = some_long_source_name |> filter g |> map h |> sum";
    auto const first = SourceFormatter::format(source, config);
    auto const second = SourceFormatter::format(first, config);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.pipeline_chain_fits_inline_4_stages", "[format]")
{
    // 4-stage pipeline that fits stays on one line
    auto const result = SourceFormatter::format("let f items = items |> split x |> filter g |> sum");
    INFO("Result: [" << result << "]");
    CHECK(result == "let f items = items |> split x |> filter g |> sum\n");
}

TEST_CASE("SourceFormatter.pipeline_chain_fits_inline_4_stages_idempotency", "[format]")
{
    const auto* const source = "let f items = items |> split x |> filter g |> sum";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

// ============================================================================
// Concat wrapping
// ============================================================================

TEST_CASE("SourceFormatter.concat_single_inline", "[format]")
{
    auto const result = SourceFormatter::format("let x = a @ b");
    INFO("Result: [" << result << "]");
    CHECK(result == "let x = a @ b\n");
}

TEST_CASE("SourceFormatter.concat_chain_fits_inline", "[format]")
{
    // Multi-element concat that fits stays on one line
    auto const result = SourceFormatter::format("let x = list1 @ list2 @ list3");
    INFO("Result: [" << result << "]");
    CHECK(result == "let x = list1 @ list2 @ list3\n");
}

TEST_CASE("SourceFormatter.concat_chain_fits_inline_idempotency", "[format]")
{
    const auto* const source = "let x = list1 @ list2 @ list3";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.concat_chain_wraps_when_exceeds_width", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 20;
    auto const result = SourceFormatter::format("let x = list1 @ list2 @ list3", config);
    INFO("Result: [" << result << "]");
    CHECK(result.find("@ list2") != std::string::npos);
    CHECK(result.find("@ list3") != std::string::npos);
}

TEST_CASE("SourceFormatter.concat_chain_wraps_when_exceeds_width_idempotency", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 20;
    const auto* const source = "let x = list1 @ list2 @ list3";
    auto const first = SourceFormatter::format(source, config);
    auto const second = SourceFormatter::format(first, config);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.concat_short_source_keeps_first_inline", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 20;
    auto const result = SourceFormatter::format("let f xs = xs @ list2 @ list3", config);
    INFO("Result: [" << result << "]");
    // "xs" (2 chars) <= maxLineWidth/3 (6), so first @ stays on same line
    CHECK(result.find("xs @ list2\n") != std::string::npos);
    CHECK(result.find("@ list3\n") != std::string::npos);
}

TEST_CASE("SourceFormatter.concat_short_source_keeps_first_inline_idempotency", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 20;
    const auto* const source = "let f xs = xs @ list2 @ list3";
    auto const first = SourceFormatter::format(source, config);
    auto const second = SourceFormatter::format(first, config);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

// ============================================================================
// Adaptive wrapping (complex elements → one-per-line)
// ============================================================================

TEST_CASE("SourceFormatter.list_complex_elements_one_per_line", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 60;
    auto const result =
        SourceFormatter::format("let fns = [fun x -> x + 1; fun x -> x * 2; fun x -> x - 3]", config);
    INFO("Result: [" << result << "]");
    // Complex elements (lambdas) should force one-per-line wrapping
    CHECK(result.find("[\n") != std::string::npos);
}

TEST_CASE("SourceFormatter.list_complex_elements_idempotency", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 60;
    const auto* const source = "let fns = [fun x -> x + 1; fun x -> x * 2; fun x -> x - 3]";
    auto const first = SourceFormatter::format(source, config);
    auto const second = SourceFormatter::format(first, config);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

// ============================================================================
// Combined scenarios
// ============================================================================

TEST_CASE("SourceFormatter.pipeline_of_long_list", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 50;
    auto const result =
        SourceFormatter::format("let x = [1; 2; 3; 4; 5; 6; 7; 8; 9; 10] |> List.sum", config);
    INFO("Result: [" << result << "]");
    // Both list wrapping and pipeline wrapping should occur
    CHECK(result.find("|> List.sum") != std::string::npos);
}

TEST_CASE("SourceFormatter.pipeline_of_long_list_idempotency", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 50;
    const auto* const source = "let x = [1; 2; 3; 4; 5; 6; 7; 8; 9; 10] |> List.sum";
    auto const first = SourceFormatter::format(source, config);
    auto const second = SourceFormatter::format(first, config);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

// ============================================================================
// Multi-line function bodies (implicit BlockExpr)
// ============================================================================

TEST_CASE("SourceFormatter.multiline_function_body", "[format]")
{
    const auto* const source = R"(let f x y =
    let z = x + y
    let w = z * 2
    if w > 10 then w - 10
    else z + w)";
    auto const result = SourceFormatter::format(source);
    INFO("Result: [" << result << "]");
    const auto* const expected = R"(let f x y =
    let z = x + y
    let w = z * 2
    if w > 10 then w - 10
    else z + w
)";
    CHECK(result == expected);
}

TEST_CASE("SourceFormatter.multiline_function_body_compound_result", "[format]")
{
    const auto* const source = R"(let f x y =
    let z = x + y
    let w = z * 2
    match w with
        | 0 -> "zero"
        | _ -> "other")";
    auto const result = SourceFormatter::format(source);
    INFO("Result: [" << result << "]");
    // Multi-line body: let-bindings followed by compound result expression
    CHECK(result.find("let z = x + y") != std::string::npos);
    CHECK(result.find("let w = z * 2") != std::string::npos);
    CHECK(result.find("match w with") != std::string::npos);
    // No braces should appear
    CHECK(result.find("{ ") == std::string::npos);
    CHECK(result.find(" }") == std::string::npos);
}

TEST_CASE("SourceFormatter.multiline_function_body_idempotency", "[format]")
{
    const auto* const source = R"(let f x y =
    let z = x + y
    let w = z * 2
    if w > 10 then w - 10
    else z + w
)";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First: [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.simple_function_stays_inline", "[format]")
{
    auto const result = SourceFormatter::format("let add x y = x + y");
    CHECK(result == "let add x y = x + y\n");
}

TEST_CASE("SourceFormatter.brace_delimited_block_keeps_braces", "[format]")
{
    auto const result = SourceFormatter::format("let x = { let a = 1; a + 2 }");
    INFO("Result: [" << result << "]");
    CHECK(result.find("{ ") != std::string::npos);
    CHECK(result.find(" }") != std::string::npos);
}

// ============================================================================
// Lazy expression formatting
// ============================================================================

TEST_CASE("SourceFormatter.lazy_int", "[format]")
{
    auto const result = SourceFormatter::format("let x = lazy 42");
    CHECK(result == "let x = lazy 42\n");
}

TEST_CASE("SourceFormatter.lazy_paren_expr", "[format]")
{
    auto const result = SourceFormatter::format("let x = lazy (1 + 2)");
    CHECK(result == "let x = lazy (1 + 2)\n");
}

TEST_CASE("SourceFormatter.lazy_with_force", "[format]")
{
    auto const result = SourceFormatter::format("let x = lazy 42; print (force x)");
    CHECK(result == "let x = lazy 42\n\nprint (force x)\n");
}

// ============================================================================
// Implicit unit function call formatting
// ============================================================================

TEST_CASE("SourceFormatter.unit_fn_definition_preserved", "[format]")
{
    auto const result = SourceFormatter::format("let f () = 42");
    CHECK(result == "let f () = 42\n");
}

TEST_CASE("SourceFormatter.implicit_unit_call_not_expanded", "[format]")
{
    // Bare `f` at statement level should NOT get `()` appended by the formatter
    auto const result = SourceFormatter::format("let f () = 42\nf");
    INFO("Result: [" << result << "]");
    // The output should contain bare `f` on its own line after the definition
    CHECK(result == "let f () = 42\n\nf\n");
}

TEST_CASE("SourceFormatter.explicit_unit_call_preserved", "[format]")
{
    // Explicit `f ()` should be preserved as-is
    auto const result = SourceFormatter::format("let f () = 42\nprint (f ())");
    INFO("Result: [" << result << "]");
    CHECK(result.find("f ()") != std::string::npos);
}

// ============================================================================
// SourceFormatter — `# endo format off` / `# endo format on` directives
// ============================================================================

TEST_CASE("SourceFormatter.format_off_preserves_multiline_pipeline", "[format]")
{
    // Without the directive, a multi-line `|>` pipeline would be collapsed onto one line.
    // Inside an off/on region, the source must be reproduced verbatim.
    const auto* const source = "let inc x = x + 1\n"
                               "# endo format off\n"
                               "5 |>\n"
                               "inc |>\n"
                               "println\n"
                               "# endo format on\n";
    auto const result = SourceFormatter::format(source);
    INFO("Result: [" << result << "]");
    CHECK(result.find("5 |>\ninc |>\nprintln") != std::string::npos);
    CHECK(result.find("# endo format off") != std::string::npos);
    CHECK(result.find("# endo format on") != std::string::npos);
}

TEST_CASE("SourceFormatter.format_off_is_idempotent", "[format]")
{
    // Formatting an already-formatted file containing a verbatim block must be a no-op
    // (this is what CI's `endo format --check` relies on).
    const auto* const source = "let inc x = x + 1\n"
                               "\n"
                               "# endo format off\n"
                               "5 |>\n"
                               "inc |>\n"
                               "println\n"
                               "# endo format on\n";
    auto const first = SourceFormatter::format(source);
    auto const second = SourceFormatter::format(first);
    INFO("First:  [" << first << "]");
    INFO("Second: [" << second << "]");
    CHECK(first == second);
}

TEST_CASE("SourceFormatter.format_off_preserves_odd_indentation", "[format]")
{
    // Arbitrary indentation inside the region must survive verbatim.
    const auto* const source = "# endo format off\n"
                               "let     x   =    42\n"
                               "# endo format on\n";
    auto const result = SourceFormatter::format(source);
    INFO("Result: [" << result << "]");
    CHECK(result.find("let     x   =    42") != std::string::npos);
}

TEST_CASE("SourceFormatter.format_off_code_outside_region_still_formatted", "[format]")
{
    // Code before and after the region is formatted normally.
    const auto* const source = "let  a  =  1\n"
                               "# endo format off\n"
                               "let     b   =   2\n"
                               "# endo format on\n"
                               "let  c  =  3\n";
    auto const result = SourceFormatter::format(source);
    INFO("Result: [" << result << "]");
    CHECK(result.find("let a = 1") != std::string::npos);         // normalized
    CHECK(result.find("let     b   =   2") != std::string::npos); // verbatim
    CHECK(result.find("let c = 3") != std::string::npos);         // normalized
}

TEST_CASE("SourceFormatter.format_off_without_on_extends_to_eof", "[format]")
{
    // An `off` with no matching `on` preserves everything to the end of the file.
    const auto* const source = "let a = 1\n"
                               "# endo format off\n"
                               "let     b   =   2\n"
                               "let     d   =   4\n";
    auto const result = SourceFormatter::format(source);
    INFO("Result: [" << result << "]");
    CHECK(result.find("let     b   =   2") != std::string::npos);
    CHECK(result.find("let     d   =   4") != std::string::npos);
}

TEST_CASE("SourceFormatter.format_off_nested_off_ignored", "[format]")
{
    // A second `off` inside an open region is ignored; the first `on` closes the region.
    const auto* const source = "# endo format off\n"
                               "let     x   =   1\n"
                               "# endo format off\n"
                               "let     y   =   2\n"
                               "# endo format on\n"
                               "let  z  =  3\n";
    auto const result = SourceFormatter::format(source);
    INFO("Result: [" << result << "]");
    CHECK(result.find("let     x   =   1") != std::string::npos);
    CHECK(result.find("let     y   =   2") != std::string::npos);
    CHECK(result.find("let z = 3") != std::string::npos); // formatted after the region closes
}

TEST_CASE("SourceFormatter.format_on_without_off_is_inert", "[format]")
{
    // A stray `on` with no preceding `off` has no effect; code is formatted normally.
    const auto* const source = "# endo format on\n"
                               "let  a  =  1\n";
    auto const result = SourceFormatter::format(source);
    INFO("Result: [" << result << "]");
    CHECK(result.find("let a = 1") != std::string::npos);
}

// ============================================================================
// Shell command environment blocks (`& { NAME = value } cmd`)
// ============================================================================

TEST_CASE("SourceFormatter.env_block_inline", "[format]")
{
    // `NAME=` without a space lexes as one word in F# mode (records too), so `=` is spaced here.
    auto const result = SourceFormatter::format(R"(&{JAMES = "James Webb";X = 1}  claude  --resume)");
    CHECK(result == "& { JAMES = \"James Webb\"; X = 1 } claude --resume\n");
}

TEST_CASE("SourceFormatter.env_block_newline_separated_joins_to_one_line", "[format]")
{
    auto const result = SourceFormatter::format("& {\n    A = \"1\"\n    B = 2\n} env\n");
    CHECK(result == "& { A = \"1\"; B = 2 } env\n");
}

TEST_CASE("SourceFormatter.env_block_in_let_binding", "[format]")
{
    auto const result = SourceFormatter::format(R"(let out = & { A = "1" } printenv A)");
    CHECK(result == "let out = & { A = \"1\" } printenv A\n");
}

TEST_CASE("SourceFormatter.env_block_value_keeps_enclosing_lambda", "[format]")
{
    // `_` inside an environment value would not refer to the lambda's parameter.
    auto const result = SourceFormatter::format(R"(let g = fun n -> & { A = f n } printenv A)");
    CHECK(result == "let g = fun n -> & { A = f n } printenv A\n");
}

TEST_CASE("SourceFormatter.env_block_wraps_one_binding_per_line", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 40;
    auto const result = SourceFormatter::format(
        R"(& { JAMES = "James Webb"; LANG = "C.UTF-8"; DEBUG = 1 } claude --resume)", config);
    CHECK(result
          == "& {\n"
             "    JAMES = \"James Webb\";\n"
             "    LANG = \"C.UTF-8\";\n"
             "    DEBUG = 1\n"
             "} claude --resume\n");
}

TEST_CASE("SourceFormatter.env_block_idempotency", "[format]")
{
    auto config = FormatConfig {};
    config.maxLineWidth = 40;
    for (auto const* const source:
         { R"(&{JAMES = "James Webb";X = 1}  claude  --resume)",
           R"(& { JAMES = "James Webb"; LANG = "C.UTF-8"; DEBUG = 1 } claude --resume)" })
    {
        auto const first = SourceFormatter::format(source, config);
        auto const second = SourceFormatter::format(first, config);
        INFO("First: [" << first << "]");
        CHECK(first == second);
    }
}

TEST_CASE("SourceFormatter.env_block_preserves_comments", "[format]")
{
    const auto* const source = "& { # settings\n"
                               "    # the name\n"
                               "    JAMES = \"James Webb\" # trailing\n"
                               "    X = 1\n"
                               "    # before close\n"
                               "} claude # after\n"
                               "echo done\n";
    auto const first = SourceFormatter::format(source);
    INFO("First: [" << first << "]");
    CHECK(first
          == "& { # settings\n"
             "    # the name\n"
             "    JAMES = \"James Webb\"; # trailing\n"
             "    X = 1\n"
             "    # before close\n"
             "} claude # after\n"
             "echo done\n");
    CHECK(SourceFormatter::format(first) == first);
}

TEST_CASE("SourceFormatter.env_block_wrapped_keeps_trailing_comment_after_command", "[format]")
{
    // A one-line block that must wrap: the comment after the command stays after the command.
    auto config = FormatConfig {};
    config.maxLineWidth = 40;
    const auto* const source =
        R"(& { JAMES = "James Webb"; LANG = "C.UTF-8"; DEBUG = 1 } claude --resume # after)";
    auto const first = SourceFormatter::format(source, config);
    CHECK(first
          == "& {\n"
             "    JAMES = \"James Webb\";\n"
             "    LANG = \"C.UTF-8\";\n"
             "    DEBUG = 1\n"
             "} claude --resume # after\n");
    CHECK(SourceFormatter::format(first, config) == first);
}
