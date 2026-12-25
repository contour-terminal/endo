// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/catalogue/BuiltinCommands.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/prompt/TestPromptLines.hpp>
#include <frontend/syntax/PromptStart.hpp>
#include <frontend/syntax/Table.hpp>
#include <frontend/syntax/TestWordScope.hpp>

using namespace endo::frontend;
using namespace endo::frontend::syntax;
using Catch::Matchers::ContainsSubstring;
using syntax::testing::TestWordScope;

namespace
{

/// The names of the kinds, and what the lines in testdata/prompt-lines.txt call a part of this kind.
struct KindInfo
{
    StartKind kind;
    std::string_view name;
    std::string_view inCorpus;
};

constexpr auto KindInfos = std::to_array<KindInfo>({
    { .kind = StartKind::Nothing, .name = "Nothing", .inCorpus = "nothing" },
    { .kind = StartKind::Construct, .name = "Construct", .inCorpus = "statement" },
    { .kind = StartKind::Command, .name = "Command", .inCorpus = "command" },
    { .kind = StartKind::Value, .name = "Value", .inCorpus = "value" },
    { .kind = StartKind::UnitCall, .name = "UnitCall", .inCorpus = "value" },
    { .kind = StartKind::VariadicCall, .name = "VariadicCall", .inCorpus = "value" },
    { .kind = StartKind::StructuredList, .name = "StructuredList", .inCorpus = "value" },
    { .kind = StartKind::Assignment, .name = "Assignment", .inCorpus = "statement" },
    { .kind = StartKind::Variables, .name = "Variables", .inCorpus = "command" },
    { .kind = StartKind::Export, .name = "Export", .inCorpus = "command" },
    { .kind = StartKind::Exit, .name = "Exit", .inCorpus = "command" },
    { .kind = StartKind::Truth, .name = "Truth", .inCorpus = "command" },
    { .kind = StartKind::Ambiguous, .name = "Ambiguous", .inCorpus = "error" },
});

[[nodiscard]] KindInfo const& infoOf(StartKind kind)
{
    auto const* const row = findRow(KindInfos, kind, &KindInfo::kind);
    REQUIRE(row != nullptr);
    return *row;
}

/// Texts that start with the same kind.
struct KindCase
{
    StartKind kind;
    std::vector<std::string_view> texts;
};

/// What the user has defined in the tests.
constexpr auto Definitions = std::string_view {
    "let x = 6 ; let y = 2 ; let test = 5 ; let xs = [3; 1] ; let greet name = name ; let now2 () = 1 ; "
    "let ll ...args = 1 ; let git ...args = 1 ; let hello name = name ; let gcc = 13 ; type Port = i64 ; "
    "type P = { a: i64 "
    "} ; import Tools"
};

/// A text that can be read in two ways, and what the hint has to show.
struct AmbiguousCase
{
    std::string_view text;
    std::vector<std::string_view> inHint;
};

} // namespace

TEST_CASE("PromptStart: what a part starts with", "[frontend][prompt][start]")
{
    auto cases = std::vector<KindCase> {
        { .kind = StartKind::Nothing, .texts = { "", "  ", "# a", "  # a" } },
        { .kind = StartKind::Construct,
          .texts = { "let a = 1",
                     "type P = { a: i64 }",
                     "type P<'a> = 'a",
                     "type P 'a = 'a",
                     "gc type P = { a: i64 }",
                     "gc type P<'a> = { a: 'a }",
                     "own type P = { a: i64 }",
                     "seq { yield 1 }",
                     "seq{ yield 1 }",
                     "import Tools.Text",
                     "open Tools",
                     "module A.B = 1",
                     "for i in xs do",
                     "private let a = 1",
                     "if x > 1 then",
                     "break",
                     "let test = 1" } },
        { .kind = StartKind::Command,
          .texts = { "ls -la",
                     "7z x a.zip",
                     "git-lfs pull",
                     "seq 1 5",
                     "open Documents",
                     "module load gcc",
                     "type git",
                     "gc",
                     "gc --prune",
                     "gc type git",
                     "own",
                     "own --all",
                     "own type git",
                     "./a.sh",
                     "~/bin/a",
                     "..",
                     ". a.endo",
                     "src/x/y",
                     R"("/opt/my app/run" --all)",
                     R"("/opt/run" > a.log)",
                     R"("$HOME"/bin/a)",
                     R"("a" | cat)",
                     R"("a" &)",
                     "$EDITOR a.txt",
                     "$EDITOR",
                     "$(which python3) -V",
                     "$(a)b",
                     "$(a) > b",
                     "$PAGER - < a",
                     "& ls",
                     "& test -f a" } },
        { .kind = StartKind::Command,
          .texts = { "sort file",
                     "time make",
                     "zip -r a.zip d",
                     "env",
                     "env -i sh",
                     R"(which "git")",
                     R"(env "A=1" make)",
                     "sort [ab].txt",
                     "head [a-c]*",
                     "cat xs" } },
        { .kind = StartKind::Command, .texts = { "192.168.0.1",    "2048-cli",        "2to3 f",
                                                 "log show",       "3*foo",           "test-runner --all",
                                                 "x-foo",          "xs2 a",           "true > a",
                                                 "true foo",       "letter",          "exit-node",
                                                 "exporter",       "for-each a",      "Makefile",
                                                 "foo = 3",        "1.1.1.1",         "ls | cat |> length",
                                                 "make |> length", "greet.exe --all", "P a",
                                                 "list a" } },
        { .kind = StartKind::Value,
          .texts = { "1+2",
                     "3*x",
                     "2 * 3",
                     "10/2",
                     "42",
                     "0xff",
                     "1.5e3",
                     "2e-3+1",
                     "5MB",
                     "5min",
                     "1..3",
                     "(sort xs)",
                     "[1; 2]",
                     "{ a = 1 }",
                     "-5" } },
        { .kind = StartKind::Value,
          .texts = { R"(exec "ls" ["-l"])",
                     R"(env "HOME")",
                     R"(println "a")",
                     R"(Path.basename "a")",
                     R"(Path.nothing "a")",
                     "Some 3",
                     "None",
                     "not true",
                     "true |> not",
                     "true == false" } },
        { .kind = StartKind::Value,
          .texts = { R"("a")",
                     "'a'",
                     R"($"{x}")",
                     R"("a" |> length)",
                     R"("a" + "b")",
                     R"("a" < "b")",
                     R"("a".b)",
                     R"("a"; ls)",
                     R"("a" # b)",
                     R"("abc)",
                     "$HOME |> println",
                     "$? == 0",
                     "$?",
                     "$? + 1",
                     "$(git rev-parse HEAD)",
                     "$(echo \")\") # a",
                     "$(a); b",
                     "$(ls -a) |> println" } },
        { .kind = StartKind::Value,
          .texts = { "x",      "x + 1",        "x+1",        "x-1",      "x-y",   "x*2+y", "x==3",
                     "x == 3", "x > 3",        "x>3",        "x.length", "xs[0]", "x; ls", "x && y",
                     "x # a",  "x |> println", "x|>println", "x +",      "x, y",  "x::xs", "x-(2)" } },
        { .kind = StartKind::Value,
          .texts = { R"(greet "a")",
                     "greet",
                     "now2 ()",
                     "Port 80",
                     "i64 x",
                     "Tools.f 1",
                     R"(greet "a" |> println)" } },
        { .kind = StartKind::UnitCall, .texts = { "now2", "now2 |> println", "now2; ls" } },
        { .kind = StartKind::VariadicCall, .texts = { "ll -a src/*.cpp", "ll", R"(git "a")", "git status" } },
        { .kind = StartKind::StructuredList,
          .texts = { "ls |> length", "ls src |> length", "ps |> length", R"(ls "a|b" |> length)" } },
        { .kind = StartKind::StructuredList,
          .texts = { "ls",
                     "ls src",
                     "ls ~/a",
                     R"(ls My\ Files)",
                     R"(ls "a *")",
                     R"(ls "a*b"/c)",
                     R"(ls "my dir"/src)",
                     "ls src/${NAME}",
                     "ls $HOME/src",
                     "ls (x)",
                     "ls # all",
                     "ls src; ps aux",
                     "ls && echo a",
                     "ls || echo a",
                     "ps",
                     "ps;",
                     "ps # all" } },
        { .kind = StartKind::Command,
          .texts = { "ls src -la", "ls '-a'",        "ls src test", "ls *.cpp", "ls [ab]", "ls {a,b}",
                     "ls | wc -l", "ls src | wc -l", "ls > a",      "ls 2> a",  "ls &",    "ls <<< a",
                     "ls $OPTS",   "ls ${OPTS}",     "ls $(pwd)",   "ls ...xs", "ps aux",  "ps -ef",
                     "ps | cat",   "ps > a",         "ps &" } },
        { .kind = StartKind::Command,
          .texts = { R"(ls "my dir"/*.txt)",
                     R"(ls "$HOME"/*.txt)",
                     "ls 'a'*",
                     "ls (src)/*.txt",
                     R"(ls "a"[bc])",
                     R"(ls "a"{b,c})" } },
        { .kind = StartKind::Ambiguous,
          .texts = { R"("/opt/my app/run")",
                     R"('/opt/run'; ls)",
                     R"("/a/b" && ls)",
                     R"("$SHELL")",
                     R"("${SHELL}")",
                     R"($"{x}/run")",
                     R"("/opt/my app/run" *)",
                     R"("/opt/run" ..)",
                     R"("/opt/run" - < a)",
                     R"("my prog" > out.txt)",
                     R"(env "/bin/zsh")",
                     "import a.png",
                     "import lower",
                     R"(import "Text.endo")",
                     R"(env "$SHELL" -l)",
                     R"(exec "$SHELL")",
                     R"(exec "$SHELL" -l)",
                     R"(exec "ls")" } },
        { .kind = StartKind::Ambiguous,
          .texts = { "x-y -v",      "x-1 --version", "x-1 a.c",  "x-1 | cat", "1+2 a",   "x-1 &",
                     "x > out.txt", "x>out.txt",     "x *",      "x ..",      "x - < a", "x.sh --all",
                     "x.sh a.txt",  "x.sh build",    "x.sh ./a", "x.sh ~/a",  "2/x",     "2/x a",
                     "3*x/2",       "x/(y+1)",       "xs[0]/2",  "x.a/2" } },
        { .kind = StartKind::Command,
          .texts = { "01/sum.py",
                     "10/sort",
                     "2024/filter.sh",
                     "x/sort",
                     "x+length xs",
                     "test-sort --all",
                     R"("$EDITOR" > a)",
                     "x/run a" } },
        { .kind = StartKind::Value,
          .texts = { "x-1 > 3",
                     "x-1 + y",
                     "x-1 |> println",
                     "x-1 # a",
                     "x+greet(1)",
                     "x > y",
                     "x.f y",
                     "x.f true",
                     "x.f _",
                     R"(x.f "a")",
                     "x > 3 && y > 2",
                     "2*x",
                     "x-1; ls",
                     "P.foo",
                     "10/4 + 1",
                     R"("hello world")",
                     R"("/a" + "b")",
                     R"("/a/b" |> println)",
                     R"("/a/b" == "c")",
                     R"("/opt/my)",
                     R"('$SHELL')",
                     R"("$HOME and more")",
                     R"(exec "ls" xs)",
                     R"(exec "ls" ([]))" } },
        { .kind = StartKind::Assignment, .texts = { "x <- 3", "foo <- 3", "x.a <- 3", "xs[0] <- 3" } },
        { .kind = StartKind::Variables, .texts = { "A=1 make", "A=1", "A= make", "x=3" } },
        { .kind = StartKind::Export, .texts = { "export A=1", "export" } },
        { .kind = StartKind::Exit, .texts = { "exit", "exit 3", "exit;" } },
        { .kind = StartKind::Truth, .texts = { "true", "false", "true; ls", "false || ls" } },
        { .kind = StartKind::Ambiguous,
          .texts = { "test -f a",
                     "x | cat",
                     "greet | cat",
                     "x/y",
                     "x/2",
                     "x = 3",
                     "sort xs",
                     "head [1; 2]",
                     "join \",\" xs",
                     "head 3 xs",
                     "find (_ > 1) xs",
                     "find (_ > 1)",
                     "find ( _.a ) x",
                     "find (greet) .",
                     "fold (fun a b -> a + b) 0 xs",
                     "head 3 [1; 2]",
                     "sort (xs)",
                     "sort a xs > out",
                     "println \"a\" > log.txt",
                     "println \"a\" >> log.txt",
                     "now2 > log.txt",
                     "greet x > /tmp/a",
                     "fetch \"http://a\" > out.html",
                     "greet x > ~/a # b",
                     "x -1",
                     "x foo",
                     "x &",
                     "ls -a |> length",
                     "ps aux |> length" } },
    };
    cases.push_back({ .kind = StartKind::Command,
                      .texts = { "sort ...xs",
                                 "sort a > xs",
                                 "sort <xs",
                                 "sort \"xs\"",
                                 "sort a [ab].txt",
                                 "sort a # xs",
                                 "sort a | join xs",
                                 "head (greet x)",
                                 "head (3)" } });
    cases.push_back({ .kind = StartKind::Value,
                      .texts = { "greet x > z",
                                 "greet x > 3.5",
                                 "greet x > y/2",
                                 "greet x > 10/2",
                                 "greet x >= y",
                                 "greet \"a > b.txt\"" } });
    auto const scope = TestWordScope { Definitions };
    for (auto const& [kind, texts]: cases)
        for (auto const text: texts)
        {
            auto const start = classifyStart(text, scope);
            CAPTURE(text, start.message, start.hint);
            CHECK(infoOf(start.kind).name == infoOf(kind).name);
            CHECK(start.message.empty() == (kind != StartKind::Ambiguous));
            CHECK(start.hint.empty() == (kind != StartKind::Ambiguous));
        }
}

TEST_CASE("PromptStart: a name without a definition is a program", "[frontend][prompt][start]")
{
    auto const scope = TestWordScope { "" };
    for (auto const* const text: { "test -f a", "x | cat", "x/y", "now2", "ll -a", "x+1", "open Tools" })
    {
        CAPTURE(text);
        CHECK(infoOf(classifyStart(text, scope).kind).name == "Command");
    }
}

TEST_CASE("PromptStart: a word that goes on with a construct is no program", "[frontend][prompt][start]")
{
    auto const scope = TestWordScope { "" };
    for (std::string const word: { "and", "do", "done", "elif", "else", "fi", "finally", "then", "with" })
    {
        CAPTURE(word);
        for (auto const* const behind: { "", " echo a", " println \"a\"" })
        {
            auto const start = classifyStart(word + behind, scope);
            CHECK(infoOf(start.kind).name == "Ambiguous");
            CHECK(start.message.starts_with("'" + word + "' "));
            CHECK_FALSE(start.hint.empty());
        }
        CHECK(infoOf(classifyStart(word + "-tool a", scope).kind).name == "Command");
        CHECK(infoOf(classifyStart("& " + word, scope).kind).name == "Command");
    }
}

TEST_CASE("PromptStart: the hint shows how to write each reading", "[frontend][prompt][start]")
{
    auto const cases = std::vector<AmbiguousCase> {
        { .text = R"("/opt/a b"; ls)", .inHint = { R"(& "/opt/a b" to)", R"(println "/opt/a b" to)" } },
        { .text = R"("/opt/a b" *)", .inHint = { R"(& "/opt/a b" *)" } },
        { .text = R"(env "/bin/zsh" -l)", .inHint = { R"(& env "/bin/zsh" -l)", R"((env "/bin/zsh"))" } },
        { .text = R"(exec "$SHELL" -l)", .inHint = { R"(& "$SHELL" -l; exit)", R"(exec "$SHELL" ["…"])" } },
        { .text = "gcc-13 a.c", .inHint = { "& gcc-13 a.c", "gcc - 13" } },
        { .text = "2/x", .inHint = { "2 / x", "./2/x" } },
        { .text = "x/(y+1)", .inHint = { "x / (y+1)" } },
        { .text = "sort xs > out", .inHint = { "(sort xs)", "& sort xs > out" } },
        { .text = "test -f a", .inHint = { "& test -f a" } },
        { .text = "test -f a && echo b", .inHint = { "& test -f a to run" } },
        { .text = "x.sh a.txt", .inHint = { "& x.sh a.txt to run" } },
        { .text = "x | cat", .inHint = { "cat <<< (x) to", "& x | cat" } },
        { .text = "x | grep a | wc", .inHint = { "grep a <<< (x) | wc" } },
        { .text = "x |", .inHint = { "… <<< (x)" } },
        { .text = "greet | cat", .inHint = { "|>", "& greet | cat" } },
        { .text = "x/y", .inHint = { "x / y", "./x/y" } },
        { .text = "x = 3", .inHint = { "let x = 3", "x <- 3" } },
        { .text = "sort xs", .inHint = { "(sort xs)", "& sort xs" } },
        { .text = "sort xs |> println", .inHint = { "(sort xs)" } },
        { .text = "head [1; 2]", .inHint = { "(head [1; 2])" } },
        { .text = "join \",\" xs", .inHint = { "(join \",\" xs)", "& join \",\" xs" } },
        { .text = "println \"a\" > log.txt",
          .inHint = { "File.writeAll \"log.txt\" (…)", "& println \"a\" > log.txt" } },
        { .text = "now2 >> a/b.txt; ls",
          .inHint = { "File.appendAll \"a/b.txt\" (…)", "& now2 >> a/b.txt to" } },
        { .text = "ls -a |> length", .inHint = { R"((ls ".")?)", "(& ls -a)?" } },
        { .text = "ps aux |> length", .inHint = { "ps ()", "(& ps aux)?" } },
    };
    auto const scope = TestWordScope { Definitions };
    for (auto const& [text, parts]: cases)
        for (auto const part: parts)
        {
            CAPTURE(text);
            CHECK_THAT(classifyStart(text, scope).hint, ContainsSubstring(std::string { part }));
        }
}

TEST_CASE("PromptStart: the lines that people type", "[frontend][prompt][start][corpus]")
{
    // Dropped syntax and commands of other shells are recognized later, so lines with an error are left out.
    auto count = std::size_t { 0 };
    for (auto const& line: endo::frontend::testing::readPromptLines(ENDO_PROMPT_LINES))
    {
        if (line.expected.starts_with("error:") || line.expected == "incomplete"
            || line.expected.contains(endo::frontend::testing::PartDivider))
            continue;
        ++count;
        auto const firstLine = std::string_view { line.text }.substr(0, line.text.find('\n'));
        auto const start = classifyStart(firstLine, TestWordScope { line.scope });
        CAPTURE(line.scope, line.text, start.message);
        CHECK(infoOf(start.kind).inCorpus == line.expected);
    }
    CHECK(count > 300);
}

TEST_CASE("PromptStart: a line that is not typed to its end", "[frontend][prompt][start][corpus]")
{
    for (auto const& line: endo::frontend::testing::readPromptLines(ENDO_PROMPT_LINES))
    {
        auto const scope = TestWordScope { line.scope };
        auto const text = std::string_view { line.text };
        for (auto const length: std::views::iota(std::size_t { 0 }, text.size()))
        {
            auto const start = classifyStart(text.substr(0, length), scope);
            CAPTURE(text.substr(0, length));
            CHECK(start.message.empty() == (start.kind != StartKind::Ambiguous));
        }
    }
}

TEST_CASE("PromptStart: no function of the library hides a program", "[frontend][prompt][start]")
{
    // The utilities of POSIX and of the GNU coreutils whose names can be those of functions.
    constexpr auto Utilities = std::to_array<std::string_view>({
        "admin",    "alias",     "ar",         "arch",      "asa",       "at",       "awk",      "b2sum",
        "base32",   "base64",    "basename",   "basenc",    "batch",     "bc",       "bg",       "c17",
        "c99",      "cal",       "cat",        "cd",        "cflow",     "chcon",    "chgrp",    "chmod",
        "chown",    "chroot",    "cksum",      "cmp",       "comm",      "command",  "compress", "cp",
        "crontab",  "csplit",    "ctags",      "cut",       "cxref",     "date",     "dd",       "delta",
        "df",       "diff",      "dir",        "dircolors", "dirname",   "du",       "echo",     "ed",
        "env",      "ex",        "expand",     "expr",      "factor",    "false",    "fc",       "fg",
        "file",     "find",      "fmt",        "fold",      "fuser",     "gencat",   "get",      "getconf",
        "getopts",  "gettext",   "grep",       "groups",    "hash",      "head",     "hostid",   "hostname",
        "iconv",    "id",        "install",    "ipcrm",     "ipcs",      "jobs",     "join",     "kill",
        "lex",      "link",      "ln",         "locale",    "localedef", "logger",   "logname",  "lp",
        "ls",       "m4",        "mailx",      "make",      "man",       "md5sum",   "mesg",     "mkdir",
        "mkfifo",   "mknod",     "mktemp",     "more",      "msgfmt",    "mv",       "newgrp",   "ngettext",
        "nice",     "nl",        "nm",         "nohup",     "nproc",     "numfmt",   "od",       "paste",
        "patch",    "pathchk",   "pax",        "pinky",     "pr",        "printenv", "printf",   "prs",
        "ps",       "ptx",       "pwd",        "read",      "readlink",  "realpath", "renice",   "rm",
        "rmdel",    "rmdir",     "runcon",     "sact",      "sccs",      "sed",      "seq",      "sh",
        "sha1sum",  "sha256sum", "shred",      "shuf",      "sleep",     "sort",     "split",    "stat",
        "stdbuf",   "strings",   "strip",      "stty",      "sum",       "sync",     "tabs",     "tac",
        "tail",     "talk",      "tee",        "test",      "time",      "timeout",  "touch",    "tput",
        "tr",       "true",      "truncate",   "tsort",     "tty",       "type",     "ulimit",   "umask",
        "unalias",  "uname",     "uncompress", "unexpand",  "unget",     "uniq",     "unlink",   "uptime",
        "users",    "uucp",      "uudecode",   "uuencode",  "uustat",    "uux",      "val",      "vdir",
        "vi",       "wait",      "wc",         "what",      "who",       "whoami",   "write",    "xargs",
        "xgettext", "yacc",      "yes",        "zcat",
    });
    auto count = std::size_t { 0 };
    for (auto const& function: Catalogue::builtIn().functions())
        if (std::ranges::contains(Utilities, function.name))
        {
            ++count;
            CAPTURE(function.name);
            CHECK((findBuiltinCommand(function.name) != nullptr
                   || std::ranges::contains(ProgramsNamedLikeFunctions, function.name)));
        }
    CHECK(count > 5);
}
