// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstdint>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/prompt/TestFrontEnd.hpp>
#include <typedtree/Text.hpp>

using namespace endo::frontend;
using Catch::Matchers::ContainsSubstring;
using endo::frontend::testing::End;
using endo::frontend::testing::TestFrontEnd;

namespace
{

using Names = std::vector<std::string>;

constexpr auto TextModule = "let twice (x: str): str = x + x\n"
                            "type Line = { number: i64; text: str }\n"
                            "type Side = | Left | Right of i64\n"
                            "let first: Line = { number = 1; text = \"a\" }\n";

/// How a part ends that fails, that could not run at all, and that changes the working directory.
End const Failed = { .end = PartEnd::Failed, .counted = Names {} };
End const Lost = { .end = PartEnd::Failed, .counted = {}, .isLost = true };

End movedTo(std::string folder)
{
    return { .end = PartEnd::Succeeded, .counted = {}, .isLost = false, .folder = std::move(folder) };
}

/// A front end with `/work/Text.endo` and the working directory `/work`.
struct TextFrontEnd: TestFrontEnd
{
    TextFrontEnd(): TestFrontEnd { .moduleFolders = { "/lib" }, .folder = "/work" }
    {
        files.addFile("/work/Text.endo", TextModule);
    }
};

/// Checks that a text has a message in it.
void checkError(std::string const& text, std::string const& part)
{
    CAPTURE(text);
    CHECK_THAT(text, ContainsSubstring(part));
}

} // namespace

TEST_CASE("PromptTypes: a module that a line imports is there on the next lines", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    CHECK(test.run("import Text") == "1-12");
    CHECK(test.modules == Names { "Text" });
    CHECK(test.notices == Names { "the module 'Text' is '/work/Text.endo'" });

    CHECK(test.run("Text.twice \"a\"") == "1-15");
    CHECK(test.run("let l: Text.Line = { number = 2; text = \"b\" }; l.text") == "1-46, 48-54");
    CHECK(test.run("match Text.Right 3 with | Text.Left -> 1 | Text.Right n -> n") == "1-61");
    CHECK(test.run("open Text; twice \"b\"; first.number; let s = Left") == "1-10, 12-21, 23-35, 37-49");
    CHECK(test.typeOf("twice") == "str -> str");
    CHECK(test.run("import Text; Text.twice \"a\"") == "1-12, 14-28");
    // Its tree and its place come only once.
    CHECK(test.modules == Names { "Text" });
    CHECK(test.notices.size() == 1);
    CHECK(test.released.empty());
}

TEST_CASE("PromptTypes: a line that imports and uses a module", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    CHECK(test.run("import Text; open Text; twice \"a\"") == "1-12, 14-23, 25-34");
    CHECK(test.modules == Names { "Text" });
    checkError(test.run("import Nothing"), "line: there is no module 'Nothing'");
    checkError(test.run("Text.none 1"), "the module 'Text' has no 'none'");
}

TEST_CASE("PromptTypes: names that a line opens hide older ones", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    CHECK(test.run("let twice x = x * 2; twice 4") == "1-20, 22-29");
    CHECK(test.run("import Text; open Text with (twice, Line)") == "1-12, 14-42");
    CHECK(test.typeOf("twice") == "str -> str");
    CHECK(test.typeOf("first").empty());
    CHECK(test.released == Names { "session:1.twice" });
    CHECK(test.run("let twice x = x * 3") == "1-20");
    CHECK(test.typeOf("twice") == "i64 -> i64");
    CHECK(test.run("open Option") == "1-12");
}

TEST_CASE("PromptTypes: when a module is given out again", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    SECTION("its tree could not run")
    {
        CHECK(test.run("import Text; Text.twice \"a\"", { Lost })
              == "1-12, 'Text' is not there, since the command that brings it did not run");
        CHECK(test.run("import Text") == "1-12");
        CHECK(test.modules == Names { "Text", "Text" });
    }
    SECTION("its tree could not run, and the file is different then")
    {
        CHECK(test.run("import Text", { Lost }) == "1-12");
        test.files.addFile("/work/Text.endo", "let other = 1\n");
        CHECK(test.run("import Text; Text.other") == "1-12, 14-24");
        // Whoever has run a module `Text` does not take another one of that name.
        CHECK(test.modules == Names { "Text", "./Text" });
    }
    SECTION("the tree ran and failed")
    {
        CHECK(test.run("import Text", { Failed }) == "1-12");
        CHECK(test.run("import Text; Text.twice \"a\"") == "1-12, 14-28");
        CHECK(test.modules == Names { "Text" });
    }
}

TEST_CASE("PromptTypes: a module that another one needs is different", "[frontend][prompt][types]")
{
    auto test = TestFrontEnd { .folder = "/work" };
    test.files.addFile("/work/A.endo", "import B\nlet a (): i64 = B.b\n");
    test.files.addFile("/work/B.endo", "let b: i64 = 1\n");
    SECTION("both could not run")
    {
        CHECK(test.run("import A", { Lost }) == "1-9");
        CHECK(test.modules == Names { "B", "A" });
        test.files.addFile("/work/B.endo", "let b: i64 = 2\n");
        // The old A would go on with the old B.
        CHECK(test.run("import A") == "1-9");
        CHECK(test.modules == Names { "B", "A", "./B", "./A" });
    }
    SECTION("a new file is found first")
    {
        test.files.addFile("/work/C.endo", "import A\nlet c (): i64 = A.a ()\n");
        CHECK(test.run("import C", { Lost }) == "1-9");
        CHECK(test.run("import C") == "1-9");
        CHECK(test.modules == Names { "B", "A", "C", "B", "A", "C" });
    }
    SECTION("they ran")
    {
        CHECK(test.run("import A") == "1-9");
        test.files.addFile("/work/B.endo", "let b: i64 = 2\n");
        test.notices.clear();
        CHECK(test.run("import A") == "1-9");
        CHECK(test.notices
              == Names { "'/work/B.endo' is different now; this shell keeps the version that it has read" });
        CHECK(test.modules == Names { "B", "A" });
    }
}

TEST_CASE("PromptTypes: a module is looked for in the present folder", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    test.files.addFile("/work/project/Text.endo", "let inProject = 1\n");
    CHECK(test.run("cd project; import Text; Text.inProject", { movedTo("/work/project") })
          == "1-11, 13-24, 26-40");

    // If the folder is not changed, the module there is not loaded, and no other one takes its place.
    CHECK(test.run("import Text; Text.inProject") == "1-12, 14-28");
    test.folder = "/work";
    CHECK(test.run("cd project && import Text; Text.twice \"a\"", { Failed })
          == "1-11, 'Text' is not there, since the command that brings it did not run");
    CHECK(test.run("cd project && import Text && open Text; twice \"a\"; ls", { Failed })
          == "1-11, the rest of the line does not run, since the 'open' in front of it did not run, and its "
             "names are not known");
    CHECK(test.run("Text.inProject") == "1-15");
}

TEST_CASE("PromptTypes: a line that skips an import or open", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    CHECK(test.run("import Text; let first = 5; let old = 1") == "1-12, 14-27, 29-40");
    CHECK(test.run("false && open Text; old; first", { Failed })
          == "1-6, 21-24, 'first' has no value, since the command that defines it did not run");
    CHECK(test.run("first") == "1-6");
    CHECK(test.run("false && import Text; Text.twice \"a\"", { Failed })
          == "1-6, 'Text' is not there, since the command that brings it did not run");
    CHECK(test.run("false || open Text; first.number", { Failed }) == "1-6, 10-19, 21-33");
}

TEST_CASE("PromptTypes: a module whose import was refused", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    // `open Text` would open a file with the program of that name, and `Text.twice` would be a program.
    auto const checkUndefined = [&](std::string const& why) {
        for (auto const* const line:
             { "open Text", "Text.twice \"a\"", "Text.first |> println", "println Text.first" })
        {
            CAPTURE(line);
            checkError(test.run(line), why);
        }
    };
    SECTION("it has a mistake")
    {
        test.files.addFile("/work/Text.endo", "let other: str = 1\n");
        checkError(test.run("import Text"), "expected str, got i64");
        checkUndefined("its definition or import had a mistake");
        test.files.addFile("/work/Text.endo", TextModule);
        CHECK(test.run("import Text; open Text") == "1-12, 14-23");
    }
    SECTION("its line has a mistake")
    {
        checkError(test.run("import Text; let x: str = 1"), "expected str, got i64");
        checkUndefined("the line that defines or imports it had a mistake");
        checkError(test.run("let x: str = ; import Text"), "line: ");
        checkUndefined("the line that defines or imports it had a mistake");
    }
    SECTION("its tree could not run")
    {
        CHECK(test.run("import Text", { Lost }) == "1-12");
        checkUndefined("its definition or import failed");
    }
}

TEST_CASE("PromptTypes: an import that names no module is no program", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    for (auto const* const line: { "import text", "import \"Text.endo\"", "import Text.endo", "import" })
    {
        CAPTURE(line);
        CHECK(test.run(line) == "line: 'import' needs the name of a module");
        auto const input = test.frontEnd.readLine(line, "/work");
        CHECK_THAT(input.diagnostics().front().hint,
                   ContainsSubstring("write import Text ") && ContainsSubstring(std::string { "& " } + line));
    }
    CHECK(test.run("& import text") == "1-14");
}

TEST_CASE("PromptTypes: the text of a module that ran", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    CHECK_FALSE(test.frontEnd.sourceOf("Text").has_value());
    CHECK(test.run("import Text", { Lost }) == "1-12");
    test.files.addFile("/work/Text.endo", "let other = 1\n");
    auto const source = test.frontEnd.sourceOf("Text");
    REQUIRE(source.has_value());
    CHECK(source->text == TextModule);
    CHECK(source->file == "/work/Text.endo");
    // A failure in a module only knows the file.
    auto const byFile = test.frontEnd.sourceOf("/work/Text.endo");
    REQUIRE(byFile.has_value());
    CHECK(byFile->text == TextModule);
}

TEST_CASE("PromptTypes: types of two modules with one name", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    test.files.addFile("/other/Text.endo", TextModule);
    test.files.addFile("/other/Show.endo", "import Text\nlet show (l: Text.Line): str = l.text\n");
    CHECK(test.run("import Text") == "1-12");
    test.folder = "/other";
    CHECK(test.run("import Show") == "1-12");
    CHECK(test.run("Show.show Text.first")
          == "line: expected Text.Line of '/other/Text.endo', got Text.Line of '/work/Text.endo'");
}

TEST_CASE("PromptTypes: the part around a place knows modules", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    auto const source = std::string { "import Text; Text.twice \"a\"" };
    auto const found = test.frontEnd.examine(source, { .line = 1, .column = 20 }, "/work");
    REQUIRE(found.has_value());
    CHECK(found->diagnostics.empty());
    REQUIRE(found->modules.modules.size() == 1);
    CHECK(found->modules.modules.front().path == "/work/Text.endo");
    CHECK(found->modules.modules.front().source == TextModule);
    // Nothing is kept of it.
    CHECK(test.frontEnd.scope().names().empty());
    test.files.addFile("/work/Text.endo", "let other = 1\n");
    CHECK(test.run("import Text; Text.other") == "1-12, 14-24");
    CHECK(test.notices.size() == 1);
}

TEST_CASE("PromptTypes: where a line looks for a module", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    test.files.addFile("/lib/Text.endo", "let fromLib = 1\n");
    CHECK(test.run("import Text; Text.fromLib") == "1-12, 14-26");
    CHECK(test.notices.empty());

    // What a module imports is looked for next to it first.
    test.files.addFile("/work/Tools.endo", "import Text\nlet t: str = Text.twice \"a\"\n");
    CHECK(test.run("import Tools; Tools.t; Text.fromLib") == "1-13, 15-22, 24-36");
    CHECK(test.modules == Names { "Text", "./Text", "Tools" });
}

TEST_CASE("PromptTypes: two modules of one name", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    test.files.addFile("/other/Text.endo", "type Line = { number: i64; text: str }\nlet two = 2\n");
    CHECK(test.run("import Text; let line = Text.first") == "1-12, 14-35");
    test.folder = "/other";
    CHECK(test.run("import Text; Text.two") == "1-12, 14-22");
    CHECK(test.modules == Names { "Text", "./Text" });
    // The older type is another one, and it is not found by its fields.
    checkError(test.run("let other: Text.Line = line"), "line: ");
    CHECK(test.run("let made = { number = 1; text = \"\" }; let same: Text.Line = made") == "1-37, 39-65");
}

TEST_CASE("PromptTypes: a file that changes", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    SECTION("after it was given out")
    {
        CHECK(test.run("import Text") == "1-12");
        test.files.addFile("/work/Text.endo", "let other = 1\n");
        test.notices.clear();
        checkError(test.run("import Text; Text.other"), "the module 'Text' has no 'other'");
        CHECK(test.run("import Text; Text.twice \"a\"") == "1-12, 14-28");
        CHECK(test.run("import Text") == "1-12");
        CHECK(test.notices.empty()); // The faulty line has said it.
        CHECK(test.modules == Names { "Text" });
    }
    SECTION("after it had a mistake")
    {
        test.files.addFile("/work/Text.endo", "let other: str = 1\n");
        checkError(test.run("import Text"), "/work/Text.endo:1:18: expected str, got i64");
        test.files.addFile("/work/Text.endo", "let other = 1\n");
        CHECK(test.run("import Text; Text.other") == "1-12, 14-24");
    }
    SECTION("after it was read, but not given out")
    {
        CHECK(test.frontEnd.readLine("import Text", test.folder).status() == InputStatus::Ready);
        test.files.addFile("/work/Text.endo", "let other = 1\n");
        CHECK(test.run("import Text; Text.other") == "1-12, 14-24");
    }
    SECTION("between the look at the line and its run")
    {
        auto input = test.frontEnd.readLine("import Text", test.folder);
        test.files.addFile("/work/Text.endo", "let other: str = 1\n");
        auto const part = input.next(PartEnd::Succeeded, test.folder);
        REQUIRE_FALSE(part.has_value());
        CHECK_THAT(part.error().front().message, ContainsSubstring("expected str, got i64"));
        CHECK_FALSE(test.frontEnd.scope().meaningOf("Text").kind == syntax::WordKind::Function);
    }
    SECTION("it is there only after the first import")
    {
        checkError(test.run("import Late"), "there is no module 'Late'");
        test.files.addFile("/work/Late.endo", "let late = 1\n");
        CHECK(test.run("import Late; Late.late") == "1-12, 14-23");
    }
}

TEST_CASE("PromptTypes: modules in folders", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    test.files.addFile("/work/Tools.endo", "let tool = 1\n");
    test.files.addFile("/work/Tools/Text.endo", "import Names\nlet greeting: str = Names.name\n");
    test.files.addFile("/work/Tools/Names.endo", "let name: str = \"Ada\"\n");
    CHECK(test.run("import Tools.Text") == "1-18");
    CHECK(test.modules == Names { "Tools.Names", "Tools.Text" });
    CHECK(test.run("import Tools.Names; Tools.Names.name; Tools.Text.greeting") == "1-19, 21-37, 39-58");
    CHECK(test.run("import Tools; Tools.tool; Tools.Text.greeting") == "1-13, 15-25, 27-46");
    // `Text` alone is another module, and was not imported.
    checkError(test.run("open Tools.Text; greeting; Text.twice \"a\""), "");
    CHECK(test.run("open Tools.Text; greeting") == "1-16, 18-26");
}

TEST_CASE("PromptTypes: an opened module of an earlier line", "[frontend][prompt][types]")
{
    auto test = TestFrontEnd {};
    CHECK(test.run("module Inner = let a = 1") == "1-25");
    CHECK(test.run("open Inner; a") == "1-11, 13-14");
    CHECK(test.run("module Inner = let b = 2") == "1-25");
    // `a` can still be used.
    CHECK(test.released.empty());
    CHECK(test.run("a; Inner.b") == "1-2, 4-11");
    CHECK(test.run("let a = 3") == "1-10");
    CHECK(test.released == Names { "session:1.Inner.a" });
}

TEST_CASE("PromptTypes: a function of a module can change the names", "[frontend][prompt][types]")
{
    auto test = TestFrontEnd { .folder = "/work" };
    test.files.addFile("/work/Go.endo",
                       "let go (): result<unit, Error> uses console, env, state = & cd \"/work/project\"\n");
    test.files.addFile("/work/project/Text.endo", "let inProject = 1\n");
    CHECK(test.run("import Go") == "1-10");
    CHECK(test.run("Go.go (); import Text; Text.inProject", { movedTo("/work/project") })
          == "1-9, 11-22, 24-38");
}

TEST_CASE("PromptTypes: looking at a line reads no module", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    CHECK(test.frontEnd.look("import Text; Text.twice \"a\"").status() == InputStatus::Ready);
    CHECK(test.frontEnd.look("import Nothing").status() == InputStatus::Ready);
    CHECK(test.run("import Text") == "1-12");
    CHECK(test.notices.size() == 1);
}

TEST_CASE("PromptTypes: a function of a module in front of '&&'", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    test.files.addFile("/work/Run.endo", "let go (): result<unit, Error> uses process = & true\n");
    auto const line = std::string { "import Run; Run.go () && println \"done\"" };
    // Its type divides the line, and that is known only if the import counts when the line is read.
    CHECK(test.run(line) == "1-11, 13-22, 26-40");
    CHECK(test.modules == Names { "Run" });
    CHECK(test.notices == Names { "the module 'Run' is '/work/Run.endo'" });
    CHECK(test.run(line, { {}, Failed }) == "1-11, 13-22");
    CHECK(test.run("import Run; open Run; go () || println \"failed\"", { {}, {}, Failed })
          == "1-11, 13-21, 23-28, 32-48");
    // Behind a part that changes the names, only next() knows the type.
    CHECK(test.run("cd /work; " + line) == "1-9, 11-21, 23-32, 36-50");
    CHECK(test.run("cd /work; " + line, { {}, {}, Failed }) == "1-9, 11-21, 23-32");
    CHECK(test.modules == Names { "Run" });

    auto const found = test.frontEnd.examine(line, { .line = 1, .column = 28 }, "/work");
    REQUIRE(found.has_value());
    CHECK(found->diagnostics.empty());
    CHECK(test.frontEnd.look(line).status() == InputStatus::Ready);
}

TEST_CASE("PromptTypes: a part that does not run loads no module", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    auto const notice = Names { "the module 'Text' is '/work/Text.endo'" };
    SECTION("it is skipped")
    {
        CHECK(test.run("cd sub && import Text", { Failed }) == "1-7");
    }
    SECTION("it stands behind an 'open' that is not known")
    {
        checkError(test.run("cd sub && import Other && open Other; import Text", { Failed }),
                   "the rest of the line does not run");
    }
    CHECK(test.modules.empty());
    CHECK(test.notices.empty());
    // Where it was found has not been said yet.
    CHECK(test.run("import Text") == "1-12");
    CHECK(test.notices == notice);
}

TEST_CASE("PromptTypes: an import counts where only the syntax does", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    // The import is noted although its line is refused, so no program of that name runs.
    checkError(test.run("cd /work; import Text; echo a; let x: str = "), "line: ");
    checkError(test.run("cd /work; import Text; echo a; let x = )"), "line: ");
    checkError(test.run("Text.twice \"a\""), "the line that defines or imports it had a mistake");
    // Behind it, its names are no programs, whose arguments would be read in another way.
    CHECK(test.run("cd /work; import Text; Text.twice (if true then \"a\" else \"b\")")
          == "1-9, 11-22, 24-62");
    CHECK(test.run("cd /work; import Text; open Text; twice (if true then \"a\" else \"b\")")
          == "1-9, 11-22, 24-33, 35-68");
}

TEST_CASE("PromptTypes: the part around a place behind commands and imports", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    auto const source = std::string { "echo a; import Text; echo b; open Text; echo c; let n = twice \"a\"" };
    auto const found =
        test.frontEnd.examine(source, { .line = 1, .column = static_cast<uint32_t>(source.size()) }, "/work");
    REQUIRE(found.has_value());
    CHECK(found->diagnostics.empty());
    REQUIRE(found->modules.modules.size() == 1);
    CHECK(found->modules.modules.front().source == TextModule);
}

TEST_CASE("PromptTypes: a long text with an import", "[frontend][prompt][types]")
{
    auto test = TextFrontEnd {};
    auto text = std::string { "import Text\nopen Text" };
    auto expected = std::string { "1-12, 1-10" };
    for ([[maybe_unused]] auto const each: std::views::iota(0, 70))
    {
        text += "\ntwice \"a\"";
        expected += ", 1-10";
    }
    CHECK(test.frontEnd.look(text).status() == InputStatus::Ready);
    CHECK(test.notices.empty());
    // The limits are only for looking.
    CHECK(test.run(text) == expected);
    CHECK(test.modules == Names { "Text" });
}

TEST_CASE("PromptTypes: a type goes on to the next lines", "[frontend][prompt][types]")
{
    auto test = TestFrontEnd {};
    CHECK(test.run("type P = { a: i64 }") == "1-20");
    for (auto const* const line: { "let p = { a = 1 }", "p.a", "let f (q: P) = q.a", "f p" })
    {
        CAPTURE(line);
        CHECK_FALSE(test.run(line).starts_with("line: "));
        CHECK_THAT(endo::typedtree::toText(*test.lastTree), ContainsSubstring("(named \"session:1\" \"P\")"));
    }

    CHECK(test.run("type P = { a: i64 }") == "1-20");
    CHECK(test.run("let q: P = p") == "line: expected P, got P (defined earlier)");
    CHECK(test.run("f { a = 1 }") == "1-12");
    CHECK(test.run("let r = { a = 1 }; f r") == "line: expected P (defined earlier), got P");
    CHECK(test.run("let ps: list<P> = [p]") == "line: expected P, got P (defined earlier)");
    CHECK(test.run("p.a") == "1-4");
}

TEST_CASE("PromptTypes: a union goes on to the next lines", "[frontend][prompt][types]")
{
    auto test = TestFrontEnd {};
    CHECK(test.run("type Shape = | Circle of f64 | Dot") == "1-35");
    CHECK(test.run("let s = Circle 2.5") == "1-19");
    CHECK(test.run("match s with | Circle r -> r | Dot -> 0.0") == "1-42");
    auto const missing = test.run("match s with | Circle r -> r");
    CHECK_THAT(missing, ContainsSubstring("Dot") && !ContainsSubstring("session:"));
    CHECK(test.run("Dot") == "1-4");

    CHECK(test.run("type Side = Left | Right of i64; Right 3") == "1-32, 34-41");
    // It is no command that somebody forgot to mark.
    CHECK(test.run("let c = Cicle 2.5") == "line: unknown name 'Cicle'");
}

TEST_CASE("PromptTypes: what else goes on to the next lines", "[frontend][prompt][types]")
{
    auto test = TestFrontEnd {};
    SECTION("the limits of a generic function")
    {
        CHECK(test.run("let larger a b = if a > b then a else b") == "1-40");
        CHECK(test.run("larger 1 2; larger \"a\" \"b\"") == "1-11, 13-27");
        CHECK_THAT(test.run("larger true false"), ContainsSubstring("cannot be compared"));
    }
    SECTION("a resource")
    {
        CHECK(test.run("let use f = (File.open \"a\" \"r\")?") == "1-33");
        auto const text = endo::typedtree::toText(*test.lastTree);
        CHECK_THAT(text, ContainsSubstring("\"f\" outlivesCommand") && ContainsSubstring("(cleanup (0 "));
        CHECK_FALSE(test.run("let g = f").empty());
        CHECK(test.run("let f = 1") == "1-10");
        // The older one is closed when the shell ends.
        CHECK(test.released.empty());
    }
    SECTION("a property")
    {
        CHECK(test.run("let mut stored = 1") == "1-19");
        CHECK(test.run("let level with get () = stored and set v = stored <- v") == "1-55");
        CHECK(test.run("level; level <- 5; level + 1") == "1-6, 8-18, 20-29");
        CHECK(test.typeOf("level") == "i64");
    }
}
