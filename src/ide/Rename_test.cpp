// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <expected>
#include <format>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Fixes.hpp>
#include <ide/Rename.hpp>
#include <ide/TestAnalysis.hpp>

using namespace endo::frontend;
using namespace endo::ide;
using Catch::Matchers::ContainsSubstring;
using core::platform::testing::FileEntry;
using endo::ide::testing::marked;
using endo::ide::testing::TestProject;
using endo::ide::testing::Workspace;

namespace
{

/// Renames what stands at the `^` of the last file.
/// @return The texts of all changed files, each behind its path if there are others; or why there are none.
[[nodiscard]] std::string renamed(std::vector<FileEntry> files, std::string_view newName)
{
    auto const [source, position] = marked(files.back().content);
    files.back().content = source;
    auto project = TestProject { files };
    auto const all = project.files();
    auto const result = rename({ .files = all,
                                 .modules = project.modules(),
                                 .catalogue = Catalogue::builtIn(),
                                 .effects = DefaultEffectChecks },
                               all.size() - 1,
                               position,
                               newName);
    if (!result)
        return "refused: " + result.error();
    auto text = std::string {};
    for (auto const& [file, edits]: *result)
    {
        auto diagnostic = Diagnostic {};
        diagnostic.fix = edits;
        if (files.size() > 1)
            text += files[file].path.generic_string() + ":\n";
        text += applyFixes(files[file].content, std::span { &diagnostic, 1 });
    }
    return text;
}

[[nodiscard]] std::string renamed(std::string_view text, std::string_view newName)
{
    return renamed({ { .path = "/p/t.endo", .content = std::string { text } } }, newName);
}

[[nodiscard]] std::string targetAt(std::string_view text)
{
    auto workspace = Workspace {};
    auto const [source, position] = marked(text);
    auto const target = renameTargetAt(workspace.analyzer().analyze("/p/t.endo", source), position);
    return target ? std::format("{} {}-{}", target->name, target->range.column, target->range.endColumn)
                  : target.error();
}

} // namespace

TEST_CASE("Rename: what can get another name", "[ide][rename]")
{
    CHECK(targetAt("let t^wice x = x + x") == "twice 5-10");
    CHECK(targetAt("type Port = i64 where self > 0\nlet p = ^tryPort 1") == "Port 12-16");
    CHECK(targetAt("^println 1") == "`println` is built in");
    CHECK(targetAt("let x = ^Some 1") == "`Some` is built in");
    CHECK(targetAt("let x: ^i64 = 1") == "`i64` is built in");
    CHECK(targetAt("let f (xs: list<(i64 where ^self > 0)>) = xs") == "`self` is a name of the language");
    CHECK(targetAt("let x = 1 ^+ 1") == "there is no name here");
    CHECK(targetAt("let export ^EDITOR = \"vi\"") == "`EDITOR` is also a variable of the environment");
}

TEST_CASE("Rename: a value with all its uses", "[ide][rename]")
{
    CHECK(renamed("let ^twice x = x + x\nlet y = twice (twice 2) # twice", "double")
          == "let double x = x + x\nlet y = double (double 2) # twice");
    CHECK(renamed("let x = 1\nlet f ^x = x + 1\nlet y = f x", "n")
          == "let x = 1\nlet f n = n + 1\nlet y = f x");
    CHECK(renamed("let ^name = \"a\"\nlet s = $\"{name} name\"", "who")
          == "let who = \"a\"\nlet s = $\"{who} name\"");
    CHECK(renamed("let ^a = 1", "a").empty());
}

TEST_CASE("Rename: types, cases and fields", "[ide][rename]")
{
    CHECK(renamed("type ^P = { x: i64 }\nlet f (p: P) = p.x", "Point")
          == "type Point = { x: i64 }\nlet f (p: Point) = p.x");
    CHECK(renamed("type S = A | ^B\nlet n s = match s with | A -> 1 | S.B -> 2\nlet b = B", "C")
          == "type S = A | C\nlet n s = match s with | A -> 1 | S.C -> 2\nlet b = C");
    CHECK(renamed("type ^Port = i64 where self > 0\nlet p = tryPort 1", "Gate")
          == "type Gate = i64 where self > 0\nlet p = tryGate 1");
}

TEST_CASE("Rename: a bare name in braces is two names", "[ide][rename]")
{
    CHECK(renamed("type P = { x: i64; y: i64 }\nlet f ^x y = { x; y }", "n")
          == "type P = { x: i64; y: i64 }\nlet f n y = { x = n; y }");
    CHECK(renamed("type P = { ^x: i64; y: i64 }\nlet f x y = { x; y }", "n")
          == "type P = { n: i64; y: i64 }\nlet f x y = { n = x; y }");
    CHECK(renamed("type P = { ^x: i64; y: i64 }\nlet f (p: P) = match p with | { x; y } -> x + y", "n")
          == "type P = { n: i64; y: i64 }\nlet f (p: P) = match p with | { n = x; y } -> x + y");
}

TEST_CASE("Rename: a name that is no name", "[ide][rename]")
{
    constexpr auto Source = std::string_view { "let ^a = 1\nlet b = a" };
    CHECK(renamed(Source, "") == "refused: `` is no name");
    CHECK(renamed(Source, "a b") == "refused: `a b` is no name");
    CHECK(renamed(Source, "match") == "refused: `match` is a word of the language");
    CHECK_THAT(renamed(Source, "1a"), ContainsSubstring("refused"));
    CHECK_THAT(renamed(Source, "_"), ContainsSubstring("refused"));
    CHECK_THAT(renamed("type S = A | ^B\nlet b = B", "b"), ContainsSubstring("refused"));
}

TEST_CASE("Rename: the meaning stays", "[ide][rename]")
{
    constexpr auto Refusal = std::string_view { "refused: with the name `b`, /p/t.endo would mean something "
                                                "else" };
    // It would hide another one, or be hidden.
    CHECK(renamed("let ^a = 1\nlet f b = a + b", "b") == Refusal);
    CHECK(renamed("let b = 1\nlet f ^a = a + b", "b") == Refusal);
    // Nobody sees the other one.
    CHECK(renamed("let ^a = 1\nlet c = a\nlet f b = b + 1", "b") == "let b = 1\nlet c = b\nlet f b = b + 1");
}

TEST_CASE("Rename: a use that is not known", "[ide][rename]")
{
    CHECK(renamed("let ^a = 1\nlet b = a\nlet = a", "c")
          == "refused: /p/t.endo:3: it is not known whether this `a` is the same");
    // A mistake elsewhere is in nobody's way.
    CHECK(renamed("let ^a = 1\nlet b = a\nlet = 2", "c") == "let c = 1\nlet b = c\nlet = 2");
}

TEST_CASE("Rename: in conditions", "[ide][rename]")
{
    CHECK(renamed("type P = { ^x: i64 }\nlet f (p: P) : i64\n    requires p.x > 0\n    = p.x", "n")
          == "type P = { n: i64 }\nlet f (p: P) : i64\n    requires p.n > 0\n    = p.n");
    CHECK(renamed("type P = { ^x: i64 } where self.x > 0\nlet p = { x = 1 }", "n")
          == "type P = { n: i64 } where self.n > 0\nlet p = { n = 1 }");
    // `self` is no name of the parameter.
    CHECK(renamed("let f (^a: i64 where self > 0) : i64 = a", "b")
          == "let f (b: i64 where self > 0) : i64 = b");
    CHECK(renamed("let f (^a: i64 where a > 0) : i64 = a", "b") == "let f (b: i64 where b > 0) : i64 = b");
}

TEST_CASE("Rename: other files", "[ide][rename]")
{
    auto const tools = FileEntry { .path = "/p/Tools.endo", .content = "let twice (x: i64) : i64 = x + x\n" };
    CHECK(renamed({ tools, { .path = "/p/a.endo", .content = "import Tools\nlet a = Tools.^twice 2\n" } },
                  "dup")
          == "/p/Tools.endo:\nlet dup (x: i64) : i64 = x + x\n"
             "/p/a.endo:\nimport Tools\nlet a = Tools.dup 2\n");
    // Another file has something of that name.
    CHECK_THAT(
        renamed({ { .path = "/p/a.endo", .content = "import Tools\nopen Tools\nlet f dup = twice dup\n" },
                  { .path = "/p/Tools.endo", .content = "let ^twice (x: i64) : i64 = x + x\n" } },
                "dup"),
        ContainsSubstring("/p/a.endo would mean something else"));
    // The local of one file is not that of another at the same place.
    CHECK(renamed({ { .path = "/p/a.endo", .content = "let f x = x + 1\n" },
                    { .path = "/p/b.endo", .content = "let f ^x = x + 1\n" } },
                  "n")
          == "/p/b.endo:\nlet f n = n + 1\n");
}

TEST_CASE("Rename: what is defined in a file that is not there", "[ide][rename]")
{
    auto workspace =
        Workspace { { { .path = "/lib/Tools.endo", .content = "let twice (x: i64) : i64 = x\n" } } };
    auto const [source, position] = marked("import Tools\nlet a = Tools.^twice 2");
    auto const analysis = workspace.analyzer().analyze("/p/t.endo", source);
    auto const file = ProjectFile { .path = "/p/t.endo", .analysis = &analysis };
    auto const result = rename({ .files = std::span { &file, 1 },
                                 .modules = workspace.modules(),
                                 .catalogue = Catalogue::builtIn(),
                                 .effects = DefaultEffectChecks },
                               0,
                               position,
                               "dup");
    REQUIRE(!result);
    CHECK(result.error()
          == "`twice` is defined in /lib/Tools.endo, which does not belong to the open folder");
}
