// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <frontend/syntax/TestParser.hpp>

using namespace endo::frontend;
using namespace endo::frontend::syntax;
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

TEST_CASE("A '//' alone on a line of a command is a comment", "[frontend][parser][command]")
{
    auto const* const source = GENERATE("& git status\n    //\n    -s", "& git status\n    //  \r\n    -s");
    CAPTURE(source);
    CHECK(parsed(source).diagnostics.empty());
}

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
        { "& echo a /// c*", "(command (run echo a))" },
        { "& echo a\n    // *c\n    b", "(command (run echo a b))" },
        { "& echo (* b *) a (* c\n *) b\nx", "(command (run echo a b))\nx" },
        { "& echo \u00FCber \u65E5\u672C \U0001F600",
          "(command (run echo \u00FCber \u65E5\u672C \U0001F600))" },
        { "& dir C:\\Users\\x \\\\server\\share C:\\x\\ D:\\",
          "(command (run dir C:\\Users\\x \\\\server\\share C:\\x\\ D:\\))" },
        { "& del C:\\x\\*.txt", "(command (run del (word C:\\x\\ (glob *) .txt)))" },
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
        { "& ls []x] [!]x]* a[^]]b",
          "(command (run ls (word (glob []x])) (word (glob [!]x]) (glob *)) (word a (glob [^]]) b)))" },
        { "& ls {[]a],b}", "(command (run ls (word (braces* {[]a],b}))))" },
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

TEST_CASE("Brackets in a word that have no pair are text", "[frontend][parser][command]")
{
    checkSample(GENERATE(values<Sample>({
        { "& a x[ [[ x[] [!] {a,b", "(command (run a x[ [[ x[] [!] {a,b))" },
        { "& a x[]/[b]", "(command (run a (word x[]/ (glob [b]))))" },
        { "[& a x[] ]", "(list (command (run a x[])))" },
        { "& a [[:alpha:]] [a][b] {[ab],c}",
          "(command (run a (word (glob [[:alpha:]])) (word (glob [a]) (glob [b])) (word (braces* "
          "{[ab],c}))))" },
        { "& a \"[\"b \"{\"c", "(command (run a (word \"[\" b) (word \"{\" c)))" },
        { "[& a \"[\" b]", "(list (command (run a (word \"[\") b)))" },
        { "[\n  & a x{\n]", "(list (command (run a x{)))" },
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

TEST_CASE("A line with a stage belongs to the command of an arm", "[frontend][parser][command]")
{
    checkSample(GENERATE(values<Sample>({
        { "match x with\n| A -> & cat f\n    | sort\n| B -> & rm y",
          "(match x (arm A (command (run cat f) (run sort))) (arm B (command (run rm y))))" },
        { "match x with\n| A -> & cat f\n | sort\n     | (lines)\n| B -> y",
          "(match x (arm A (command (run cat f) (run sort) (function lines))) (arm B y))" },
        { "match x with\n| A ->\n    & cat f\n  | sort\n| B ->\n    & a\n    & b\n      | c",
          "(match x (arm A (command (run cat f) (run sort))) "
          "(arm B (block (command (run a)) (command (run b) (run c)))))" },
        { "try & a\nwith\n| A -> & b\n   | c\n| B -> d",
          "(try (command (run a)) with (arm A (command (run b) (run c))) (arm B d))" },
        { "match x with\n| A -> match y with\n       | C -> & a\n         | b\n       | D -> & c\n| B -> & "
          "d\n  | e",
          "(match x (arm A (match y (arm C (command (run a) (run b))) (arm D (command (run c))))) "
          "(arm B (command (run d) (run e))))" },
        { "(match x with\n | A -> & a\n   | b\n | B -> c)",
          "(match x (arm A (command (run a) (run b))) (arm B c))" },
        { "xs |> each (fun x -> match x with\n | A -> & a\n   | b\n | B -> c)",
          "(|> xs (call each (lambda x (match x (arm A (command (run a) (run b))) (arm B c)))))" },
        { "match x with\n| A -> let y = & a\n         | b\n       y\n| B -> c",
          "(match x (arm A (block (let y (command (run a) (run b))) y)) (arm B c))" },
        { "match x with\n| A -> lazy & a\n    | b\n| B -> c",
          "(match x (arm A (lazy (command (run a) (run b)))) (arm B c))" },
        { "match x with\n| A -> (& a\n| b)\n| B -> c",
          "(match x (arm A (command (run a) (run b))) (arm B c))" },
        // A line in the column of the arms is an arm, even if the command stands further left.
        { "let r = match x with\n        | A ->\n    & a\n        | B -> & b",
          "(let r (match x (arm A (command (run a))) (arm B (command (run b)))))" },
        // As long as no arm begins a line, the first `|` that does is one.
        { "match x with | A -> & a\n    | B -> & b\n      | c",
          "(match x (arm A (command (run a))) (arm B (command (run b) (run c))))" },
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

TEST_CASE("What only looks like a command is none", "[frontend][parser][command]")
{
    checkSample(GENERATE(values<Sample>({
        { "let f x =\n    g -x", "(let f (x) (- g x))" },
        { "f x\n  -y", "(- (call f x) y)" },
        { "let g x =\n    a - b", "(let g (x) (- a b))" },
        { "a / b", "(/ a b)" },
    })));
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
