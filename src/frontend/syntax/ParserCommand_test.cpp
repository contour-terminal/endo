// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <frontend/syntax/TestParser.hpp>

using namespace endo::frontend;
using namespace endo::frontend::syntax;
using Catch::Matchers::ContainsSubstring;
using testing::isSound;
using testing::outcome;
using testing::parsed;
using testing::Sample;
using testing::shown;

namespace
{

/// Checks that a source has no errors, prints as expected, and that its tree is sound.
void checkSample(Sample const& sample)
{
    CAPTURE(sample.source);
    CHECK(outcome(sample.source) == sample.printed);
    CHECK(isSound(parsed(sample.source).file));
}

/// A source with one mistake.
struct Mistake
{
    std::string_view source;
    uint32_t line;            ///< Where the error is.
    uint32_t column;          ///< Where the error is.
    std::string_view message; ///< A part of the message or the hint.
};

/// Checks that there is one error, where it is and what it says.
void checkMistake(Mistake const& mistake)
{
    auto const result = parsed(mistake.source);
    auto const text = shown(result, mistake.source);
    CAPTURE(mistake.source);
    CHECK_THAT(text, ContainsSubstring(std::string { mistake.message }));
    CHECK(result.diagnostics.size() == 1);
    CHECK(isSound(result.file));
    if (result.diagnostics.empty())
        return;
    CHECK(result.diagnostics.front().range.line == mistake.line);
    CHECK(result.diagnostics.front().range.column == mistake.column);
}

/// @return The command that a statement consists of, or null.
CommandExpr const* commandOf(File const& file)
{
    if (file.statements.empty())
        return nullptr;
    auto const* const statement = std::get_if<ExprStmt>(&file.statements.front()->node);
    return statement != nullptr ? std::get_if<CommandExpr>(&statement->expr->node) : nullptr;
}

/// @return A range as `line:column-line:column`.
std::string shownRange(SourceRange const& range)
{
    return std::format("{}:{}-{}:{}", range.line, range.column, range.endLine, range.endColumn);
}

} // namespace

TEST_CASE("Words of a command are read as they are written", "[frontend][parser][command]")
{
    checkSample(GENERATE(values<Sample>({
        { "& ls", "(command (run ls))" },
        { "&ls", "(command (run ls))" },
        { "& git log --oneline -n 5", "(command (run git log --oneline -n 5))" },
        { "& git log --format='%H %s'", "(command (run git log (word --format= \"%H %s\")))" },
        { "& git log --format=%H", "(command (run git log --format=%H))" },
        { "& 7z a x.7z", "(command (run 7z a x.7z))" },
        { "& echo type true Error Some let if match fun ref in",
          "(command (run echo type true Error Some let if match fun ref in))" },
        { "& echo 1 -1 0x1F 1.50 1e5 007 0b 2KB", "(command (run echo 1 -1 0x1F 1.50 1e5 007 0b 2KB))" },
        { "& echo a=b =c == = a==b", "(command (run echo a=b =c == = a==b))" },
        { "& a -- - --x -", "(command (run a -- - --x -))" },
        { "& echo a,b : a:b ::1 @x a@b %d + ^x ! a!b .. ../x ./... ...",
          "(command (run echo a,b : a:b ::1 @x a@b %d + ^x ! a!b .. ../x ./... ...))" },
        { "& echo a#b http://x/y #c", "(command (run echo a#b http://x/y))" },
        { "& echo a // c", "(command (run echo a))" },
        { "& echo (* b *) a (* c\n *) b\nx", "(command (run echo a b))\nx" },
        { "& echo \u00FCber \u65E5\u672C \U0001F600",
          "(command (run echo \u00FCber \u65E5\u672C \U0001F600))" },
        { "& dir C:\\Users\\x \\\\server\\share C:\\x\\ D:\\",
          "(command (run dir C:\\Users\\x \\\\server\\share C:\\x\\ D:\\))" },
        { "& printf a\\nb", "(command (run printf a\\nb))" },
        { "& git show HEAD~2 a~ --x=~/y", "(command (run git show HEAD~2 a~ --x=~/y))" },
        { "& find . -exec echo {} +", "(command (run find . -exec echo {} +))" },
        { "& git show x@{1} a{b}c {", "(command (run git show x@{1} a{b}c {))" },
        { "& echo requires uses where because", "(command (run echo requires uses where because))" },
    })));
}

TEST_CASE("The special parts of a word are marked", "[frontend][parser][command]")
{
    checkSample(GENERATE(values<Sample>({
        { "& ls *.txt", "(command (run ls (word (glob *) .txt)))" },
        { "& ls **/a?[b-d]e", "(command (run ls (word (glob **) /a (glob ?) (glob [b-d]) e)))" },
        { "& ls \"*.txt\" '*' \"~\" '{a,b}'",
          "(command (run ls (word \"*.txt\") (word \"*\") (word \"~\") (word \"{a,b}\")))" },
        { "& ls ~ ~/y ~bob ~bob/y",
          "(command (run ls (word (home)) (word (home) /y) (word (home bob)) (word (home bob) /y)))" },
        { "& cp file{1,2} x", "(command (run cp (word file (braces {1,2})) x))" },
        { "& cp {1..3}.txt {*.c,b} x",
          "(command (run cp (word (braces {1..3}) .txt) (word (braces* {*.c,b})) x))" },
        { "& cp a{b,{c,d}}e x", "(command (run cp (word a (braces {b,{c,d}}) e) x))" },
        { "& a b\"c d\"e'f'g", "(command (run a (word b \"c d\" e \"f\" g)))" },
        { "& a \"\" ''", "(command (run a (word \"\") (word \"\")))" },
        { "& a ~\"x\"", "(command (run a (word ~ \"x\")))" },
        { "& a \"b\"#c 'd'//e", "(command (run a (word \"b\" #c) (word \"d\" //e)))" },
        { "& echo \"a \\\" b\" c", "(command (run echo (word \"a \\\" b\") c))" },
    })));
}

TEST_CASE("Values in a command", "[frontend][parser][command]")
{
    checkSample(GENERATE(values<Sample>({
        { "& wc -l (file)", "(command (run wc -l (value file)))" },
        { "& rm (file) b", "(command (run rm (value file) b))" },
        { "& rm (dir.path) (f x) (\"a\" + b)",
          "(command (run rm (value (. dir path)) (value (call f x)) (value (+ \"a\" b))))" },
        { "& a ((x)) (if p then q else r)", "(command (run a (value x) (value (if p q r))))" },
        { "& echo $\"a {x} b\" c", "(command (run echo (word (interpolate \"a \" x \" b\")) c))" },
        { "& echo $\"{f \"x\" { a = 1 }}{{}}\" c",
          "(command (run echo (word (interpolate (call f \"x\" (record (a 1))) \"{}\")) c))" },
        { "& echo --x=$\"{y}\"z", "(command (run echo (word --x= (interpolate y) z)))" },
        { "& cmd ...args", "(command (run cmd (splat args)))" },
        { "& cmd a ...(f x) b", "(command (run cmd a (splat (call f x)) b))" },
        { "& echo (& date) b", "(command (run echo (value (command (run date))) b))" },
        { "& echo ((& date)?)", "(command (run echo (value (? (command (run date))))))" },
        { "$\"a {(& ls x{b})} c\"", "(interpolate \"a \" (command (run ls x{b})) \" c\")" },
        { "$\"{(& ls \"a\" | (f { a = 1 }))}c\"",
          "(interpolate (command (run ls (word \"a\")) (function (call f (record (a 1))))) \"c\")" },
        { "$\"{ { a = (& ls) } }c\"", "(interpolate (record (a (command (run ls)))) \"c\")" },
        { "$\"{& ls}c\"", "(interpolate (command (run ls)) \"c\")" },
    })));
}

TEST_CASE("The name of a program tells what it can be", "[frontend][parser][command]")
{
    checkSample(GENERATE(values<Sample>({
        { "& ./deploy.sh a b", "(command (run-path ./deploy.sh a b))" },
        { "& /usr/bin/env x", "(command (run-path /usr/bin/env x))" },
        { "& ../x", "(command (run-path ../x))" },
        { "& ~/bin/x", "(command (run-path (word (home) /bin/x)))" },
        { "& C:\\x.exe", "(command (run-path C:\\x.exe))" },
        { "& \"grep\" x", "(command (run-quoted (word \"grep\") x))" },
        { "& 'X:/Program Files/!T/t.exe' --help",
          "(command (run-quoted (word \"X:/Program Files/!T/t.exe\") --help))" },
        { "& $\"{dir}/x\" y", "(command (run-quoted (word (interpolate dir \"/x\")) y))" },
        { "& gr\"ep\"", "(command (run-quoted (word gr \"ep\")))" },
        { "& a | ./b | \"c\"", "(command (run a) (run-path ./b) (run-quoted (word \"c\")))" },
    })));
}

TEST_CASE("Pipelines", "[frontend][parser][command]")
{
    checkSample(GENERATE(values<Sample>({
        { "& git log --oneline | head -n 5", "(command (run git log --oneline) (run head -n 5))" },
        { "& cat notes.txt | grep TODO", "(command (run cat notes.txt) (run grep TODO))" },
        { "let log = (& git log --oneline | (lines))?",
          "(let log (? (command (run git log --oneline) (function lines))))" },
        { "& a|b|c", "(command (run a) (run b) (run c))" },
        { "& a | (lines) | b", "(command (run a) (function lines) (run b))" },
        { "& a | (fun t -> t) | (f 1)", "(command (run a) (function (lambda t t)) (function (call f 1)))" },
        { "& git log\n  --oneline\n  | head\n      -n 5\n  | (lines)\nx",
          "(command (run git log --oneline) (run head -n 5) (function lines))\nx" },
        { "& a\n| b\n| c\nx", "(command (run a) (run b) (run c))\nx" },
        { "& a |\n  b\nx", "(command (run a) (run b))\nx" },
        { "& a # c\n  # d\n\n  | b", "(command (run a) (run b))" },
    })));
}

TEST_CASE("Redirects", "[frontend][parser][command]")
{
    checkSample(GENERATE(values<Sample>({
        { "& cmd > out.txt 2>&1", "(command (run cmd (> out.txt) (2>&1)))" },
        { "& cmd >> a 2> b < c", "(command (run cmd (>> a) (2> b) (< c)))" },
        { "& cmd &> a", "(command (run cmd (&> a)))" },
        { "& cmd &>> a", "(command (run cmd (&>> a)))" },
        { "& cmd 2>> a", "(command (run cmd (2>> a)))" },
        { "& cmd >a b", "(command (run cmd b (> a)))" },
        { "& cmd a>b", "(command (run cmd a (> b)))" },
        { "& cmd a2>b", "(command (run cmd a2 (> b)))" },
        { "& cmd 2 > b", "(command (run cmd 2 (> b)))" },
        { "& cmd > (file) < \"a b\"", "(command (run cmd (> (value file)) (< (word \"a b\"))))" },
        { "& cmd > $\"{d}/x\"", "(command (run cmd (> (word (interpolate d \"/x\")))))" },
        { "& cmd > a | b 2>&1 | c", "(command (run cmd (> a)) (run b (2>&1)) (run c))" },
        { "& cmd > ~/x", "(command (run cmd (> (word (home) /x))))" },
    })));
}

TEST_CASE("The environment of a command", "[frontend][parser][command]")
{
    checkSample(GENERATE(values<Sample>({
        { "& { A = \"1\" } cmd", "(command (env (A \"1\")) (run cmd))" },
        { "& { A = \"1\"; B_2 = f x } ./cmd a | b",
          "(command (env (A \"1\") (B_2 (call f x))) (run-path ./cmd a) (run b))" },
        { "& {\n    A = 1\n    B = (& hostname)\n  } cmd a",
          "(command (env (A 1) (B (command (run hostname)))) (run cmd a))" },
        { "& { A = \"1\" } \"cmd\" a", "(command (env (A \"1\")) (run-quoted (word \"cmd\") a))" },
    })));
}

TEST_CASE("Where a command ends", "[frontend][parser][command]")
{
    checkSample(GENERATE(values<Sample>({
        { "& a\n& b\nxs[0]", "(command (run a))\n(command (run b))\n(index xs 0)" },
        { "& a\n  -b\n  c\n(x, y)", "(command (run a -b c))\n(tuple x y)" },
        { "& a\n'b' |> f", "(command (run a))\n(|> \"b\" f)" },
        { "& a |> f", "(|> (command (run a)) f)" },
        { "& a b\n  |> f c", "(|> (command (run a b)) (call f c))" },
        { "(& a) |> f", "(|> (command (run a)) f)" },
        { "(& a b)? |> f", "(|> (? (command (run a b))) f)" },
        { "(& a\nb\n| c)", "(command (run a b) (run c))" },
        { "let ll ...args = & exa -l ...args", "(let ll (...args) (command (run exa -l (splat args))))" },
        { "let f () =\n    & a\n    & b", "(let f (()) (block (command (run a)) (command (run b))))" },
        { "let x = & date\nx", "(let x (command (run date)))\nx" },
        { "let x = & a\n    b\n    | c\nx", "(let x (command (run a b) (run c)))\nx" },
        { "if (& test -f x) then\n    & a\nelse\n    & b",
          "(if (command (run test -f x)) (command (run a)) (command (run b)))" },
        { "if x then & a\nelse & b", "(if x (command (run a)) (command (run b)))" },
        { "match x with\n| A -> & a\n| B ->\n    & b\n    | c\n| _ -> & d",
          "(match x (arm A (command (run a))) (arm B (command (run b) (run c))) (arm _ (command (run d))))" },
        { "(match x with\n | A -> & a\n | _ -> & b)",
          "(match x (arm A (command (run a))) (arm _ (command (run b))))" },
        { "try & a\nwith\n| Error e -> & b",
          "(try (command (run a)) with (arm (Error e) (command (run b))))" },
        { "try\n    & a\nfinally\n    & b", "(try (command (run a)) finally (command (run b)))" },
        { "xs |> each (fun x -> & a (x) b)", "(|> xs (call each (lambda x (command (run a (value x) b)))))" },
        { "for x in xs do & a", "(for x xs (command (run a)))" },
        { "[(& a b); (& c)]", "(list (command (run a b)) (command (run c)))" },
        { "[& a [b]]", "(list (command (run a (word (glob [b])))))" },
        { "{ a = & b c }", "(record (a (command (run b c))))" },
        { "((& a), 1)", "(tuple (command (run a)) 1)" },
        { "f (& a) b", "(call f (command (run a)) b)" },
        { "lazy & a", "(lazy (command (run a)))" },
        { "module M =\n    let f () = & a\n    let g () = & b",
          "(module M (block (let f (()) (command (run a))) (let g (()) (command (run b)))))" },
    })));
}

TEST_CASE("Parentheses around a command are kept", "[frontend][parser][command]")
{
    auto const isCaptured = [](std::string_view source) {
        auto const result = parsed(source);
        auto const& statement = std::get<ExprStmt>(result.file.statements.front()->node);
        auto const* const paren = std::get_if<Paren>(&statement.expr->node);
        return paren != nullptr && std::holds_alternative<CommandExpr>(paren->inner->node);
    };
    CHECK(isCaptured("(& a)"));
    CHECK(!isCaptured("& a"));
}

TEST_CASE("Words, parts and stages know where they stand", "[frontend][parser][command]")
{
    auto const result = parsed("& { A = 1 } \u00FC/x b\"c d\"*.t (f) 2> \"o\" \\\n");
    auto const good = parsed("& { A = 1 } \u00FC/x b\"c d\"*.t (f) 2> \"o\"\n  | (g)  # c");
    CHECK(result.diagnostics.size() == 1);
    CHECK(good.diagnostics.empty());
    auto const* const command = commandOf(good.file);
    CHECK(command != nullptr);
    if (command == nullptr)
        return;
    CHECK(shownRange(good.file.statements.front()->range) == "1:1-2:8");
    CHECK(command->stages.size() == 2);
    CHECK(shownRange(command->env.front().range) == "1:5-1:10");
    auto const& stage = std::get<ProgramStage>(command->stages.front());
    CHECK(shownRange(stage.range) == "1:13-1:37");
    CHECK(shownRange(stage.program.range) == "1:13-1:16");
    CHECK(shownRange(stage.arguments[0].range) == "1:17-1:26");
    CHECK(shownRange(stage.arguments[1].range) == "1:27-1:30");
    CHECK(shownRange(stage.redirects[0].range) == "1:31-1:37");
    auto ranges = std::vector<std::string> {};
    for (auto const& part: stage.arguments[0].parts)
        ranges.push_back(shownRange(part.range));
    CHECK(ranges == std::vector<std::string> { "1:17-1:18", "1:18-1:23", "1:23-1:24", "1:24-1:26" });
    CHECK(stage.arguments[0].isQuoted());
    CHECK(!stage.program.isQuoted());
    CHECK(shownRange(std::get<FunctionStage>(command->stages.back()).range) == "2:5-2:8");
}

TEST_CASE("A call that could be a command is marked", "[frontend][parser][command]")
{
    auto const isMarked = [](std::string_view source) {
        auto const result = parsed(source);
        CHECK(result.diagnostics.empty());
        auto const& statement = std::get<ExprStmt>(result.file.statements.front()->node);
        auto const* const call = std::get_if<Call>(&statement.expr->node);
        return call != nullptr && call->maybeCommand;
    };
    CHECK(isMarked("git status"));
    CHECK(isMarked("echo \"a\" 1 true"));
    CHECK(!isMarked("f (x)"));
    CHECK(!isMarked("f [x]"));
    CHECK(!isMarked("(f) x"));
}

TEST_CASE("Commands without '&' are errors", "[frontend][parser][command]")
{
    constexpr auto Message = std::string_view { "commands in files start with '&'" };
    checkMistake(GENERATE_COPY(values<Mistake>({
        { "ls -la", 1, 1, Message },
        { "cd ..", 1, 1, Message },
        { "cd ../x", 1, 1, Message },
        { "./run.sh", 1, 1, Message },
        { "./run.sh a > b", 1, 1, Message },
        { "../run.sh", 1, 1, Message },
        { "~/run.sh", 1, 1, Message },
        { "/usr/bin/x y", 1, 1, Message },
        { "git commit -m \"x\"", 1, 1, Message },
        { "npm install --save x", 1, 1, Message },
        { "let f () =\n    npm install --save x", 2, 5, Message },
        { "let f () =\n    ./x\nf ()", 2, 5, Message },
        { "ls *.txt", 1, 1, Message },
        { "ls ~", 1, 1, Message },
        { "cd /tmp > /tmp/out.txt", 1, 1, Message },
        { "find /test -type d", 1, 1, Message },
        { "echo hi > >(cat)", 1, 1, Message },
        { "set-user-var A=B value", 1, 1, Message },
    })));
}

TEST_CASE("What only looks like a command is none", "[frontend][parser][command]")
{
    checkSample(GENERATE(values<Sample>({
        { "let f x =\n    g -x", "(let f (x) (- g x))" },
        { "f x\n  -y", "(- (call f x) y)" },
        { "let g x =\n    a - b", "(let g (x) (- a b))" },
        { "a / b", "(/ a b)" },
    })));
}

TEST_CASE("Syntax of the prompt is an error with its replacement", "[frontend][parser][command]")
{
    constexpr auto Prompt = std::string_view { "only available at the prompt" };
    checkMistake(GENERATE_COPY(values<Mistake>({
        { "& echo `date`", 1, 8, "(& date)?" },
        { "& echo $(date +%s)", 1, 8, "(& date +%s)?" },
        { "let x = $(git log)", 1, 9, "(& git log)?" },
        { "let x = `git log`", 1, 9, "(& git log)?" },
        { "& echo ${HOME}", 1, 8, "env \"HOME\"" },
        { "& echo $HOME", 1, 8, "env \"HOME\"" },
        { "& rm $HOME", 1, 6, "env \"HOME\"" },
        { "& rm ~/$HOME", 1, 8, "env \"HOME\"" },
        { "& rm a$HOME", 1, 7, "env \"HOME\"" },
        { "& rm \"a b\"$c", 1, 11, "env \"c\"" },
        { "& rm \"a $HOME\"", 1, 9, "$\"a {HOME}\"" },
        { "& $EDITOR x", 1, 3, "env \"EDITOR\"" },
        { "& echo $1", 1, 8, "args" },
        { "& echo $@", 1, 8, "args" },
        { "& echo $?", 1, 8, Prompt },
        { "& echo $$", 1, 8, Prompt },
        { "& echo ${X:-1}", 1, 8, Prompt },
        { "& diff <(a) b", 1, 8, Prompt },
        { "& a > >(b)", 1, 7, Prompt },
        { "& a && b", 1, 5, Prompt },
        { "& a&&b", 1, 4, Prompt },
        { "& a\n&& b", 2, 1, Prompt },
        { "& a || b", 1, 5, Prompt },
        { "& a &", 1, 5, Prompt },
        { "& a& b", 1, 4, Prompt },
        { "& get http://x?a=1&b=2", 1, 19, "put the argument in quotes" },
        { "& a | & b", 1, 7, "only the first stage" },
        { "& a |& b", 1, 6, "only the first stage" },
        { "& cat <<EOF", 1, 7, Prompt },
        { "& cat <<-EOF", 1, 7, Prompt },
        { "& cat <<< a", 1, 7, Prompt },
        { "& a >&2", 1, 5, Prompt },
        { "& a 1> b", 1, 5, Prompt },
        { "& a 3> b", 1, 5, Prompt },
        { "& a 2>&3", 1, 5, Prompt },
        { "& a 2>&-", 1, 5, Prompt },
        { "& echo a; rm b", 1, 9, "';' does not separate commands" },
        { "[& a; & b]", 1, 5, "';' does not separate commands" },
        { "& A=1 b", 1, 3, "& { A = \"1\" }" },
        { "& ! a", 1, 3, Prompt },
        { "& [ -f x ]", 1, 3, "not available in files" },
        { "if [ -f x ]; then", 1, 12, "not available in files" },
        { "while a; do", 1, 8, "not available in files" },
        { "export X=1", 1, 1, "let export NAME = value" },
        { "let passthrough f () = & vim", 1, 5, "no longer needed" },
        { "open-json \"f\" as { name: str }", 1, 15, Prompt },
        { "f x |> from-json as Row", 1, 18, Prompt },
        { "ps aux | grep x", 1, 8, Prompt },
    })));
}

TEST_CASE("Mistakes in commands", "[frontend][parser][command]")
{
    checkMistake(GENERATE(values<Mistake>({
        { "&", 1, 2, "expected a command after '&'" },
        { "&\nx", 1, 2, "expected a command after '&'" },
        { "(&)", 1, 3, "expected a command after '&'" },
        { "& a |", 1, 6, "expected a command after '|'" },
        { "& a |\nx", 1, 6, "expected a command after '|'" },
        { "& | a", 1, 3, "expected a command after '&'" },
        { "& a | | b", 1, 7, "expected a command after '|'" },
        { "& > a", 1, 3, "expected a command after '&'" },
        { "& (f) a", 1, 3, "exec" },
        { "& ...a", 1, 3, "exec" },
        { "& a | (f) b", 1, 11, "a function in a pipeline has no arguments" },
        { "& a | (f) > b", 1, 11, "a function in a pipeline has no arguments" },
        { "& a >", 1, 6, "expected a file after '>'" },
        { "& a > | b", 1, 7, "expected a file after '>'" },
        { "& a > ...x", 1, 7, "expected a file after '>'" },
        { "& a b(c)", 1, 6, "$\"…{value}…\"" },
        { "& a (c)b", 1, 8, "$\"…{value}…\"" },
        { "& a (c)//b", 1, 8, "$\"…{value}…\"" },
        { "& a \"b\"(c)", 1, 8, "$\"…{value}…\"" },
        { "& a ...b.c", 1, 5, "...(list)" },
        { "& a ...[b]", 1, 5, "...(list)" },
        { "& a ...b\"c\"", 1, 9, "...(list)" },
        { "& a ->b", 1, 5, "put '->' in quotes" },
        { "& a => b", 1, 5, "put '=>' in quotes" },
        { "& a >= b", 1, 5, "'>=' has no meaning in a command" },
        { "& pip x>=1.0", 1, 8, "'>=' has no meaning in a command" },
        { "& a <- b", 1, 5, "'<-' has no meaning in a command" },
        { "& rm my\\ file", 1, 6, "a '\\' does not change what follows" },
        { "& find . \\( x", 1, 10, "a '\\' does not change what follows" },
        { "& find . -x \\;", 1, 13, "a '\\' does not change what follows" },
        { "& rm \\*", 1, 6, "a '\\' does not change what follows" },
        { "& rm a \\\n  b", 1, 8, "a '\\' does not change what follows" },
        { "& rm {~/a,b}", 1, 6, "'~' only stands for the home directory at the start of a word" },
        { "& rm -r /tmp //server/share", 1, 14, "'//' starts a comment" },
        { "& echo a }", 1, 10, "'}' in quotes" },
        { "& echo a]b", 1, 9, "']' in quotes" },
        { "& echo it's", 1, 10, "is not closed" },
        { "& echo \"a", 1, 8, "is not closed" },
        { "& echo a\u00A0b", 1, 9, "" },
        { "& echo \u201Ca\u201D", 1, 8, "use straight quotes" },
        { "(& echo a\nlet x = 1", 1, 10, "')'" },
        { "& rm 'a\xFF'", 1, 6, "not valid UTF-8" },
        { "& rm $\"{x}\xFF\"", 1, 6, "not valid UTF-8" },
        { "& rm a\xFF", 1, 7, "not valid UTF-8" },
        { "& {} a", 1, 4, "" },
        { "& { A = 1; A = 2 } a", 1, 12, "'A' is set twice" },
        { "& { a-b = 1 } a", 1, 5, "is not the name of an environment variable" },
        { "& { A } a", 1, 5, "expected '=' and a value" },
        { "& { A = 1 }", 1, 12, "expected a command after '}'" },
        { "if & a then b", 1, 4, "put the command in parentheses" },
        { "while & a do b", 1, 7, "put the command in parentheses" },
        { "match & a with | _ -> b", 1, 7, "put the command in parentheses" },
        { "for x in & ls do\n    & rm (x)", 1, 10, "put the command in parentheses" },
        { "if x then & a else b", 1, 15, "'else' would be an argument" },
        { "if x then\n    & a else\n    b", 2, 9, "'else' would be an argument" },
        { "let x = & date in x", 1, 16, "'in' would be an argument" },
        { "match x with | A -> & a | B -> & b", 1, 29, "put '->' in quotes" },
        { "& a\n  requires x", 2, 3, "'requires'" },
    })));
}

TEST_CASE("The parser goes on behind a wrong command", "[frontend][parser][command]")
{
    auto const source = std::string_view { "& a $x\n  $y\n& b && c\n& d\nlet f () =\n  & e `\n  & f\nx" };
    auto const result = parsed(source);
    CAPTURE(shown(result, source));
    CHECK(result.diagnostics.size() == 3);
    CHECK_THAT(print(result.file), ContainsSubstring("(command (run d))"));
    CHECK(print(result.file).ends_with("\nx"));
}

TEST_CASE("Every character of a word gets into its text", "[frontend][parser][command]")
{
    // All printable ASCII characters in the middle of a word: they are either kept or an error.
    for (auto const code: std::views::iota(33, 127))
    {
        auto const character = static_cast<char>(code);
        auto const word = std::format("a{}b", character);
        auto const result = parsed(std::format("& rm {} c", word));
        auto const* const command = commandOf(result.file);
        if (!result.diagnostics.empty() || command == nullptr)
            continue;
        CAPTURE(word);
        CHECK(command->stages.size() == (character == '|' ? 2 : 1));
        auto const& stage = std::get<ProgramStage>(command->stages.front());
        auto text = std::string {};
        if (!stage.arguments.empty())
            for (auto const& part: stage.arguments.front().parts)
                text += part.text;
        auto const isSeparator = std::string_view { "|<>" }.contains(character);
        CHECK(text == (isSeparator ? std::string { "a" } : word));
    }
}
