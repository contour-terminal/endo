// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <vector>

#include <frontend/check/Checker.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/NotLowered.hpp>
#include <frontend/check/TestLowering.hpp>
#include <frontend/syntax/TestCorpus.hpp>

using namespace endo;
using namespace endo::frontend;
using core::platform::testing::FileEntry;
using core::platform::testing::InMemoryFileSystem;

namespace
{

/// A checker and the files that it sees. Modules are also looked for in `/lib`.
class Workspace
{
  public:
    explicit Workspace(std::vector<FileEntry> const& entries)
    {
        for (auto const& entry: entries)
            write(entry.path.generic_string(), entry.content);
    }

    void write(std::string const& path, std::string const& content)
    {
        REQUIRE(_files.writeFile(path, content).has_value());
    }

    [[nodiscard]] std::vector<CheckResult> check(std::string const& path)
    {
        return _checker.check(_files.readFile(path).value(), path);
    }

    [[nodiscard]] ExaminedFile examine(std::string const& path)
    {
        return _checker.examine(_files.readFile(path).value(), path);
    }

    [[nodiscard]] Checker const& checker() const noexcept { return _checker; }

  private:
    InMemoryFileSystem _files;
    FileModuleSource _source { _files, { "/lib" } };
    Checker _checker { builtInLibrary().catalogue, _source };
};

/// @return Each result on a line: the file, whether it has a tree, and its messages with their lines.
[[nodiscard]] std::string summaryOf(std::vector<CheckResult> const& results)
{
    auto text = std::string {};
    for (auto const& result: results)
    {
        text += std::format("{}{}{}\n",
                            result.file,
                            result.tree ? " tree" : "",
                            result.reported == Reported::Again ? " again" : "");
        for (auto const& diagnostic: result.diagnostics)
        {
            CHECK(diagnostic.file == result.file);
            text += std::format("  {}: {}\n", diagnostic.range.line, diagnostic.message);
        }
    }
    return text;
}

/// @return Each entry with its place, as `2:5 requires`.
[[nodiscard]] std::vector<std::string> placesOf(std::vector<NotChecked> const& entries)
{
    return entries | std::views::transform([](NotChecked const& entry) {
               return std::format("{}:{} {}", entry.range.line, entry.range.column, entry.what);
           })
           | std::ranges::to<std::vector>();
}

/// @return The result for a script without imports.
[[nodiscard]] CheckResult resultOf(std::string const& source, std::string const& path = "/a.endo")
{
    auto results = Workspace { { { .path = path, .content = source } } }.check(path);
    REQUIRE(results.size() == 1);
    return std::move(results.front());
}

/// Counts what nothing checks by the members of the structs of the syntax tree, whatever their names are, so
/// that a struct that gets a clause later is counted too.
class Counter
{
  public:
    template <typename Part>
    void count(Part const& part)
    {
        if constexpr (requires { part.uses->effects; })
            uses += part.uses ? 1 : 0;
        if constexpr (std::is_same_v<Part, syntax::Clause>)
            ++clauses;
        if constexpr (std::is_same_v<Part, syntax::CommandExpr>)
            ++commands;
        if constexpr (std::is_same_v<Part, syntax::Assert> || std::is_same_v<Part, syntax::Assume>)
            ++claims;
        if constexpr (std::is_same_v<Part, syntax::TypeDecl> || std::is_same_v<Part, syntax::ConditionedType>)
            conditions += part.condition ? 1 : 0;
        if constexpr (requires { part.node; })
            std::visit([&](auto const& node) { count(node); }, part.node);
        if constexpr (requires { Part::Children; })
            std::apply([&](auto... members) { (countIn(part.*members), ...); }, Part::Children);
    }

    std::size_t uses = 0;
    std::size_t clauses = 0;
    std::size_t commands = 0;
    std::size_t claims = 0;
    std::size_t conditions = 0;

  private:
    template <typename Member>
    void countIn(Member const& member)
    {
        if constexpr (requires { member.valueless_by_exception(); })
        {
            std::visit([&](auto const& part) { countIn(part); }, member);
        }
        else if constexpr (requires { member.begin(); })
        {
            for (auto const& element: member)
                countIn(element);
        }
        else if constexpr (requires { *member; })
        {
            if (member)
                countIn(*member);
        }
        else
        {
            count(member);
        }
    }
};

/// Finds no module because of an error.
class BrokenSource final: public ModuleSource
{
  public:
    [[nodiscard]] std::expected<LoadedModule, ImportError> load(
        std::string_view moduleName, std::filesystem::path const& /*importer*/) override
    {
        return std::unexpected { ImportError {
            .message = std::format("cannot read '{}'", moduleName), .searched = {}, .hint = {} } };
    }

    [[nodiscard]] std::filesystem::path canonical(std::filesystem::path const& path) const override
    {
        return path;
    }
};

} // namespace

TEST_CASE("Checker: a program and its modules in a fixed order")
{
    auto workspace = Workspace { {
        { .path = "/a.endo", .content = "import C\nimport A\nprintln (A.next (C.next 1))\n" },
        { .path = "/A.endo", .content = "import B\nlet next (n: i64): i64 = B.next n\n" },
        { .path = "/B.endo", .content = "let next (n: i64): i64 = n + 1\n" },
        { .path = "/C.endo", .content = "import B\nlet next (n: i64): i64 = B.next n\n" },
    } };
    auto const results = workspace.check("/a.endo");
    CHECK(summaryOf(results) == "/a.endo tree\n/B.endo tree\n/C.endo tree\n/A.endo tree\n");
    CHECK(workspace.checker().checkedModules() == 3);
    auto const names = results | std::views::transform(&CheckResult::module) | std::ranges::to<std::vector>();
    CHECK(names == std::vector<std::string> { "", "B", "C", "A" });
    for (auto const& result: results)
    {
        CAPTURE(result.file);
        CHECK(result.isCorrect());
        CHECK(result.reported == Reported::First);
        CHECK(!result.source.empty());
        REQUIRE(result.tree);
        CHECK(testing::mistakesOf(*result.tree).empty());
        CHECK(result.tree->fileName() == result.file);
    }
}

TEST_CASE("Checker: the kind of a file comes from its name")
{
    using enum typedtree::FileKind;
    auto const [path, kind] = GENERATE(table<std::string, typedtree::FileKind>({
        { "/a.endo", Script },
        { "/Tools.endo", Module },
        { "/init.endo", Session },
        { "/completers/git.endo", Session },
        { "/completers/Hosts.endo", Module },
    }));
    CAPTURE(path);
    auto const result = resultOf("let f (n: i64): i64 = n\n", path);
    REQUIRE(result.tree);
    CHECK(result.tree->kind() == kind);
    CHECK(testing::mistakesOf(*result.tree).empty());
}

TEST_CASE("Checker: the types of a session file belong to its session")
{
    auto const result = resultOf("type Point = { x: i64 }\nlet p = { x = 1 }\nprintln p.x\n", "/init.endo");
    REQUIRE(result.tree);
    CHECK(typedtree::isSessionName(result.tree->moduleName()));
    CHECK(testing::mistakesOf(*result.tree).empty());
    CHECK(typedtree::toText(*result.tree).contains("(named \"session:file\" \"Point\")"));
}

TEST_CASE("Checker: a module is checked and reported once")
{
    auto workspace = Workspace { {
        { .path = "/a.endo", .content = "import Lib\nprintln Lib.good\n" },
        { .path = "/b.endo", .content = "import Lib\nimport Other\nprintln (Lib.good + Other.n)\n" },
        { .path = "/Lib.endo", .content = "let good = 1\nlet wrong: i64 = \"a\"\n" },
        { .path = "/Other.endo", .content = "import Lib\nlet n = Lib.good\n" },
    } };
    auto const error = std::string { "  2: expected i64, got str\n" };
    auto const first = workspace.check("/a.endo");
    CHECK(summaryOf(first) == "/a.endo\n/Lib.endo\n" + error);
    CHECK(!first.front().isCorrect());
    CHECK(first.front().faultyModules == std::vector<std::string> { "/Lib.endo" });

    auto const second = workspace.check("/b.endo");
    CHECK(summaryOf(second) == "/b.endo\n/Other.endo\n");
    CHECK(second.front().faultyModules == std::vector<std::string> { "/Lib.endo" });
    CHECK(second.back().faultyModules == std::vector<std::string> { "/Lib.endo" });
    CHECK(workspace.checker().checkedModules() == 2);

    // Who asks for a file gets a whole result, and can tell that it is not the first.
    CHECK(summaryOf(workspace.check("/Lib.endo")) == "/Lib.endo again\n" + error);
    CHECK(summaryOf(workspace.check("/a.endo")) == "/a.endo again\n");
    CHECK(workspace.checker().checkedModules() == 2);
}

TEST_CASE("Checker: a file that was asked for is not reported again as a module")
{
    auto workspace = Workspace { {
        { .path = "/Lib.endo", .content = "let wrong: i64 = \"a\"\n" },
        { .path = "/a.endo", .content = "import Lib\nprintln 1\n" },
    } };
    CHECK(summaryOf(workspace.check("/Lib.endo")) == "/Lib.endo\n  1: expected i64, got str\n");
    auto const results = workspace.check("/a.endo");
    CHECK(summaryOf(results) == "/a.endo\n");
    CHECK(!results.front().isCorrect());
}

TEST_CASE("Checker: a module with another text is another module")
{
    auto workspace = Workspace { {
        { .path = "/a.endo", .content = "import Lib\nprintln (Lib.n + 1)\n" },
        { .path = "/Lib.endo", .content = "let n = 1\n" },
    } };
    CHECK(summaryOf(workspace.check("/a.endo")) == "/a.endo tree\n/Lib.endo tree\n");
    workspace.write("/Lib.endo", "let n = \"a\"\n");
    auto const results = workspace.check("/a.endo");
    REQUIRE(results.size() == 2);
    CHECK(results.front().diagnostics.size() == 1);
    CHECK(results.back().reported == Reported::First);
    CHECK(results.back().tree);
    CHECK(workspace.checker().checkedModules() == 2);
}

TEST_CASE("Checker: programs with different modules of one name")
{
    // Both programs have a module Text, and both use /lib/Make.endo with its own neighbour Text.
    auto const text = std::string { "type Line = { text: str }\nlet read (l: Line): str = l.text\n" };
    auto const number = std::string { "type Line = { text: i64 }\nlet read (l: Line): i64 = l.text\n" };
    auto workspace = Workspace { {
        { .path = "/p/a.endo",
          .content = "import Text\nimport Tools.Make\nimport Tools.Text\n"
                     "println (Tools.Text.read (Tools.Make.make \"a\"))\n"
                     "println (Text.read { Text.Line.text = 1 })\n" },
        { .path = "/p/wrong.endo",
          .content = "import Text\nimport Tools.Make\nprintln (Text.read (Tools.Make.make \"a\"))\n" },
        { .path = "/p/Text.endo", .content = number },
        { .path = "/p/Tools/Text.endo", .content = text },
        { .path = "/p/Tools/Make.endo",
          .content = "import Text\nlet make (s: str): Text.Line = { text = s }\n" },
        { .path = "/p/Tools/b.endo",
          .content = "import Make\nimport Text\nprintln (Text.read (Make.make \"a\"))\n" },
        { .path = "/q/c.endo",
          .content = "import Text\nlet l: Text.Line = { text = true }\nprintln (Text.read l)\n" },
        { .path = "/q/Text.endo",
          .content = "type Line = { text: bool }\nlet read (l: Line): bool = l.text\n" },
    } };
    // In a program of its own folder, Tools.Make is Make and its Text is the only one.
    for (auto const* const path: { "/p/Tools/b.endo", "/q/c.endo", "/p/wrong.endo", "/p/Tools/b.endo" })
    {
        CAPTURE(path);
        auto const results = workspace.check(path);
        auto const isWrong = std::string_view { path } == "/p/wrong.endo";
        CAPTURE(summaryOf(results));
        CHECK(results.front().isCorrect() != isWrong);
        CHECK(results.front().tree.has_value() != isWrong);
        if (isWrong)
        {
            REQUIRE(results.front().diagnostics.size() == 1);
            CHECK(results.front().diagnostics.front().message == "expected Text.Line, got Tools.Text.Line");
        }
    }
    // Text and Make, Text of /q, and under their other names again; Text of /p.
    CHECK(workspace.checker().checkedModules() == 6);
}

TEST_CASE("Checker: circular imports")
{
    auto workspace = Workspace { {
        { .path = "/a.endo", .content = "import A\nprintln (A.f 1)\n" },
        { .path = "/A.endo", .content = "import B\nlet f (n: i64): i64 = B.g n\n" },
        { .path = "/B.endo", .content = "import A\nlet g (n: i64): i64 = A.f n\n" },
        { .path = "/c.endo", .content = "import B\nprintln (B.g 1)\n" },
        { .path = "/Self.endo", .content = "import Self\nlet x = Self.x\n" },
    } };
    CHECK(summaryOf(workspace.check("/a.endo"))
          == "/a.endo\n/B.endo\n  1: circular import: A -> B -> A\n/A.endo\n");
    // From here the circle closes in the other file, which is an error at a new place.
    CHECK(summaryOf(workspace.check("/c.endo"))
          == "/c.endo\n/A.endo again\n  1: circular import: B -> A -> B\n");
    CHECK(summaryOf(workspace.check("/a.endo")) == "/a.endo again\n");
    CHECK(summaryOf(workspace.check("/Self.endo")) == "/Self.endo\n  1: the module 'Self' imports itself\n");
}

TEST_CASE("Checker: a module that cannot be read")
{
    auto source = BrokenSource {};
    auto checker = Checker { builtInLibrary().catalogue, source };
    auto const text = std::string { "import Lib\nlet x: Lib.T = Lib.make 1\nprintln (Lib.f x)\n" };
    CHECK(summaryOf(checker.check(text, "a.endo")) == "a.endo\n  1: cannot read 'Lib'\n");
    // At the prompt there is no file.
    CHECK(checker.check("let x = 1\n", {}).front().tree);
    CHECK(checker.check("let x = 1\n", {}).front().reported == Reported::First);
}

TEST_CASE("Checker: a file that is no UTF-8")
{
    auto const bytes = GENERATE(as<std::string> {}, "let x = \xFF", "# \xE4\nlet = )", "\xFF\xFEl");
    auto workspace = Workspace { {
        { .path = "/a.endo", .content = "import Lib\nprintln (Lib.f 1)\n" },
        { .path = "/Lib.endo", .content = "let f (n: i64): i64 = n\n" + bytes },
    } };
    CHECK(summaryOf(workspace.check("/a.endo")) == "/a.endo\n/Lib.endo\n  2: this is not valid UTF-8\n");
    auto const results = workspace.check("/Lib.endo");
    REQUIRE(results.front().diagnostics.size() == 1);
    CHECK(summaryOf(results) == "/Lib.endo again\n  2: this is not valid UTF-8\n");
    CHECK(results.front().diagnostics.front().hint == "save the file as UTF-8");
}

TEST_CASE("Checker: what is not UTF-8 has a place in characters")
{
    auto const result = resultOf("let a = \"\u00E4\"\n# \u00E4\u20AC\xFF");
    REQUIRE(result.diagnostics.size() == 1);
    CHECK(result.diagnostics.front().range
          == SourceRange { .line = 2, .column = 5, .endLine = 2, .endColumn = 6 });
}

TEST_CASE("Checker: errors in a module cause no others")
{
    auto const lib =
        GENERATE(as<std::string> {},
                 "let f (n: i64): i64 = )\ntype T = { a: i64 }\nlet x = 1\n",
                 "let f (n: i64): i64 = missing n\ntype T = { a: i64 }\nlet x = f 1\n",
                 "import Gone\nlet f (n: i64): i64 = Gone.f n\ntype T = { a: Gone.T }\nlet x = f 1\n",
                 "type T = { a: Missing }\nlet f (n: i64): i64 = n\nlet x = f 1\n");
    CAPTURE(lib);
    auto workspace = Workspace { {
        { .path = "/a.endo",
          .content = "import Lib\nimport Middle\nlet g (t: Lib.T) = t.a\nprintln (Lib.f Lib.x)\n"
                     "println (Middle.h 1)\n" },
        { .path = "/Middle.endo", .content = "import Lib\nlet h (n: i64): i64 = Lib.f n\n" },
        { .path = "/Lib.endo", .content = lib },
    } };
    auto const results = workspace.check("/a.endo");
    CAPTURE(summaryOf(results));
    REQUIRE(results.size() == 3);
    CHECK(results.at(0).diagnostics.empty());
    CHECK(std::ranges::count(results.at(1).diagnostics, Severity::Error, &Diagnostic::severity) == 1);
    CHECK(results.at(2).diagnostics.empty());
    CHECK(std::ranges::none_of(results, [](auto const& result) { return result.tree.has_value(); }));
}

TEST_CASE("Checker: a warning does not prevent the tree")
{
    auto const result =
        resultOf("let f (n: i64): i64 =\n    match n with\n    | _ -> 1\n    | 2 -> 3\nprintln (f 1)\n");
    REQUIRE(result.diagnostics.size() == 1);
    CHECK(result.diagnostics.front().severity == Severity::Warning);
    CHECK(result.isCorrect());
    CHECK(result.tree);
}

TEST_CASE("Checker: what is not checked is listed with its place")
{
    auto const result = resultOf("uses io\n"
                                 "type Port = i64 where self > 0\n"
                                 "let half (n: i64 where self > 0): i64 uses none\n"
                                 "    requires n > 0\n"
                                 "    ensures result > 0\n"
                                 "    =\n"
                                 "    assert n > 0\n"
                                 "    assume n > 1 because \"b\"\n"
                                 "    n\n"
                                 "let call (f: i64 -> i64 uses net) = f 1\n");
    for (auto const& diagnostic: result.diagnostics)
        UNSCOPED_INFO(diagnostic.range.line << ": " << diagnostic.message);
    CHECK(result.diagnostics.empty());
    CHECK(placesOf(result.notChecked)
          == std::vector<std::string> { "1:1 uses",
                                        "2:23 where",
                                        "3:24 where",
                                        "3:39 uses",
                                        "4:5 requires",
                                        "5:5 ensures",
                                        "7:5 assert",
                                        "8:5 assume",
                                        "10:25 uses" });
    CHECK(result.tree);
}

TEST_CASE("Checker: a module with statements")
{
    auto const source = std::string { "let f (n: i64): i64 = n\nprintln \"a\"\nlet x = 1\n" };
    CHECK(placesOf(resultOf(source, "/Lib.endo").notChecked)
          == std::vector<std::string> { "2:1 module top level" });
    CHECK(resultOf(source).notChecked.empty());
}

TEST_CASE("Checker: a file that needs what is not supported yet has no tree and no error")
{
    auto const command = resultOf("& git status\nprintln \"a\"\n");
    CHECK(command.diagnostics.empty());
    CHECK(command.isCorrect());
    REQUIRE(!command.notChecked.empty());
    CHECK(command.notChecked.front()
          == NotChecked { .range = command.notChecked.front().range, .what = "command" });
    // The entries that say why come from the table, so this works until its last row is gone.
    auto const isReason = [](NotChecked const& entry) {
        return entry.what.starts_with(NotLoweredPrefix);
    };
    CHECK(command.tree.has_value() == std::ranges::none_of(command.notChecked, isReason));
}

TEST_CASE("Checker: resources that the program closes itself")
{
    auto const result = resultOf("let f (path: str) =\n"
                                 "    let manual file = File.openRead path\n"
                                 "    file\n");
    REQUIRE(result.manualResources.size() == 1);
    CHECK(result.manualResources.front().line == 2);
    CHECK(result.manualResources.front().column == 5);
}

TEST_CASE("Checker: a file is examined without lowering")
{
    auto workspace = Workspace { {
        { .path = "/a.endo", .content = "import Lib\nimport Mid\nlet x = Lib.good\nlet y: i64 = \"a\"\n" },
        { .path = "/Mid.endo", .content = "import Lib\nlet n = Lib.good\n" },
        { .path = "/Lib.endo", .content = "let good = 1\nlet wrong: i64 = \"a\"\n" },
    } };
    auto const linesOf = [](std::vector<Diagnostic> const& diagnostics) {
        return diagnostics | std::views::transform([](Diagnostic const& each) { return each.range.line; })
               | std::ranges::to<std::vector>();
    };
    auto const typeOfX = [](ExaminedFile const& file) {
        auto const type = file.typed.exports.find("x");
        return type == file.typed.exports.end() ? std::string {} : toString(type->second);
    };
    auto const checkModules = [&](ExaminedFile const& file) {
        REQUIRE(file.modules.modules.size() == 2);
        CHECK(file.imported.size() == 2);
        CHECK(file.faultyModules == std::vector<std::string> { "/Lib.endo" });
        auto const& lib = file.modules.modules.front();
        CHECK(lib.path == "/Lib.endo");
        CHECK(lib.source.starts_with("let good"));
        CHECK(lib.file.statements.size() == 2);
        auto const found = lib.diagnostics.all() | std::ranges::to<std::vector>();
        CHECK(linesOf(found) == std::vector<uint32_t> { 2 });
        CHECK(file.modules.modules.back().file.statements.size() == 2);
        CHECK(file.modules.modules.back().diagnostics.all().empty());
    };

    auto const first = workspace.examine("/a.endo");
    CHECK(linesOf(first.diagnostics) == std::vector<uint32_t> { 4 });
    CHECK(first.name == "/a.endo");
    CHECK(first.typed.resolved.file.statements.size() == 4);
    CHECK(typeOfX(first) == "i64");
    checkModules(first);
    CHECK(workspace.checker().checkedModules() == 2);

    // Only the file has changed, and only that is checked.
    workspace.write("/a.endo", "import Lib\nimport Mid\nlet x = \"b\"\nlet z = (\n");
    auto const second = workspace.examine("/a.endo");
    CHECK(linesOf(second.diagnostics).size() == 1);
    CHECK(typeOfX(second) == "str");
    checkModules(second);
    CHECK(workspace.checker().checkedModules() == 2);
    CHECK(first.imported == second.imported);

    // One module has changed, and what imports it is checked again too.
    workspace.write("/Lib.endo", "let good = 2\n");
    CHECK(workspace.examine("/a.endo").faultyModules.empty());
    CHECK(workspace.checker().checkedModules() == 4);
}

TEST_CASE("Checker: to examine a file changes nothing for the results")
{
    auto workspace = Workspace { {
        { .path = "/a.endo", .content = "import Lib\nimport Bad\nprintln Lib.n\n" },
        { .path = "/b.endo", .content = "import Lib\nprintln Lib.n\n" },
        { .path = "/Lib.endo", .content = "let n = 1\n" },
        { .path = "/Bad.endo", .content = "let n: i64 = \"a\"\n" },
    } };
    CHECK(workspace.examine("/a.endo").faultyModules.size() == 1);
    CHECK(summaryOf(workspace.check("/b.endo")) == "/b.endo tree\n/Lib.endo tree\n");
    CHECK(summaryOf(workspace.check("/a.endo")) == "/a.endo\n/Bad.endo\n  1: expected i64, got str\n");
    // Each was examined, and checked once more for its tree; nothing after that.
    CHECK(workspace.checker().checkedModules() == 4);
    CHECK(workspace.examine("/a.endo").faultyModules.size() == 1);
    CHECK(summaryOf(workspace.check("/a.endo")) == "/a.endo again\n");
    CHECK(workspace.checker().checkedModules() == 4);
}

TEST_CASE("Checker: only the latest text of a file is kept")
{
    auto workspace = Workspace { {
        { .path = "/a.endo", .content = "import Top\nimport Other\nprintln (Top.n + Other.n)\n" },
        { .path = "/Top.endo", .content = "import Mid\nlet n = Mid.n\n" },
        { .path = "/Mid.endo", .content = "import Lib\nlet n = Lib.n\n" },
        { .path = "/Lib.endo", .content = "let n = 0\n" },
        { .path = "/Other.endo", .content = "let n = 1\n" },
    } };
    CHECK(summaryOf(workspace.check("/a.endo"))
          == "/a.endo tree\n/Lib.endo tree\n/Mid.endo tree\n/Top.endo tree\n/Other.endo tree\n");
    for (auto const round: std::views::iota(1, 6))
    {
        CAPTURE(round);
        workspace.write("/Lib.endo", std::format("let n = {}\n", round));
        CHECK(workspace.examine("/a.endo").diagnostics.empty());
        // Those that import it, directly or not, are replaced with it. The fourth module is checked once.
        CHECK(workspace.checker().keptModules() == 4);
        CHECK(workspace.checker().checkedModules() == 4 + (3 * static_cast<std::size_t>(round)));
    }
    // The same for what was reported: a text that comes back is new again, with its tree.
    CHECK(summaryOf(workspace.check("/a.endo")) == "/a.endo tree again\n/Lib.endo tree\n");
    workspace.write("/Lib.endo", "let n = 0\n");
    CHECK(summaryOf(workspace.check("/a.endo")) == "/a.endo tree again\n/Lib.endo tree\n");
    CHECK(workspace.checker().keptModules() == 4);
}

TEST_CASE("Checker: every program of the corpus")
{
    auto const programs = syntax::testing::corpus(ENDO_STRICT_TESTS_DIR);
    auto files = InMemoryFileSystem {};
    for (auto const& program: programs)
        REQUIRE(files.writeFile("/" + program.name, program.source).has_value());
    auto source = FileModuleSource { files, {} };
    auto checker = Checker { builtInLibrary().catalogue, source };
    auto trees = std::size_t { 0 };
    auto total = Counter {};
    for (auto const& program: programs)
    {
        CAPTURE(program.name);
        auto const results = checker.check(program.source, "/" / syntax::testing::pathOf(program));
        auto const& result = results.front();

        auto const hasMistake =
            program.source.contains("# expect-error:") || program.source.contains("# expect-parse-error:");
        CHECK(result.isCorrect() != hasMistake);

        // The mistake is in the program itself, and nothing else is reported.
        auto const found = testing::messages(result.diagnostics);
        CAPTURE(found);
        for (auto const* const directive: { "# expect-error:", "# expect-parse-error:" })
            for (auto const& message: syntax::testing::valuesOf(program, directive))
                CHECK(found.contains(message));
        if (!hasMistake)
            CHECK(found.empty());
        CHECK(std::ranges::all_of(results | std::views::drop(1),
                                  [](CheckResult const& module) { return module.diagnostics.empty(); }));

        // What is listed is all that is in the syntax tree.
        auto diagnostics = Diagnostics { program.name };
        auto counter = Counter {};
        auto const file = syntax::parse(program.source, program.name, diagnostics);
        counter.count(file);
        for (auto const& statement: file.statements)
            counter.count(*statement);
        auto listed = std::map<std::string, std::size_t> {};
        for (auto const& entry: result.notChecked)
            ++listed[entry.what];
        CHECK(listed["uses"] == counter.uses);
        CHECK(listed["requires"] + listed["ensures"] + listed["invariant"] + listed["decreases"]
              == counter.clauses);
        CHECK(listed["where"] == counter.conditions);
        CHECK(listed["assert"] + listed["assume"] == counter.claims);
        CHECK(listed["command"] == counter.commands);
        CHECK(std::ranges::is_sorted(result.notChecked, {}, &NotChecked::range));
        total.uses += counter.uses;
        total.clauses += counter.clauses;
        total.commands += counter.commands;
        total.claims += counter.claims;
        total.conditions += counter.conditions;

        if (result.tree)
        {
            CHECK(testing::mistakesOf(*result.tree).empty());
            ++trees;
            // Who stores proofs by the numbers of the marks can take them from the tree or from its text.
            auto const read = typedtree::fromText(typedtree::toText(*result.tree));
            REQUIRE(read);
            CHECK(std::ranges::equal(
                result.tree->marks(), read->marks(), [](auto const& left, auto const& right) {
                    return left.kind == right.kind && left.range == right.range;
                }));
        }
        auto const isReason = [](NotChecked const& entry) {
            return entry.what.starts_with(NotLoweredPrefix);
        };
        CHECK(result.tree.has_value()
              == (result.isCorrect() && std::ranges::none_of(result.notChecked, isReason)));
    }
    CHECK(trees > 140);
    CHECK(total.uses > 0);
    CHECK(total.clauses > 0);
    CHECK(total.commands > 0);
    CHECK(total.claims == 0); // The corpus has none; another test case does.
    CHECK(total.conditions > 0);
}

TEST_CASE("Checker: a long chain of modules")
{
    constexpr auto Length = 60;
    auto entries = std::vector<FileEntry> { { .path = "/a.endo", .content = "import M0\nprintln (M0.f 1)\n" },
                                            { .path = std::format("/M{}.endo", Length),
                                              .content = "let f (n: i64): i64 = missing\n" } };
    for (auto const index: std::views::iota(0, Length))
        entries.push_back(
            { .path = std::format("/M{}.endo", index),
              .content = std::format("import M{0}\nlet f (n: i64): i64 = M{0}.f n\n", index + 1) });
    auto const results = Workspace { entries }.check("/a.endo");
    REQUIRE(results.size() == Length + 2);
    CHECK(results.at(1).diagnostics.size() == 1);
    CHECK(std::ranges::count_if(results, [](auto const& result) { return !result.diagnostics.empty(); })
          == 1);
    CHECK(results.front().faultyModules.size() == 1);
}

TEST_CASE("Checker: the path of a file tells what it can do with the shell's properties",
          "[frontend][checker][properties]")
{
    auto const set = std::string { "Prompt.spacing <- 0" };
    auto files =
        Workspace { { FileEntry { .path = "/c/init.endo", .content = set },
                      FileEntry { .path = "/c/completers/a.endo", .content = set },
                      FileEntry { .path = "/c/completers/b.endo", .content = "let x = Prompt.spacing" },
                      FileEntry { .path = "/c/script.endo", .content = set } } };
    auto const messagesOf = [&](std::string const& path) {
        auto const results = files.check(path);
        REQUIRE(results.size() == 1);
        CHECK(results.front().tree.has_value() == results.front().diagnostics.empty());
        return testing::messages(results.front().diagnostics);
    };
    CHECK(messagesOf("/c/init.endo").empty());
    CHECK(messagesOf("/c/completers/a.endo")
          == "1:1 a completer cannot set 'Prompt.spacing' -> set it in init.endo\n");
    CHECK(messagesOf("/c/completers/b.endo").empty());
    CHECK(
        messagesOf("/c/script.endo")
        == "1:1 'Prompt.spacing' belongs to the shell and can only be used in init.endo -> move it there\n");
}

TEST_CASE("Checker: a 'match' on a property needs all cases", "[frontend][checker][properties]")
{
    auto files = Workspace { { FileEntry {
        .path = "/c/init.endo",
        .content =
            "open Prompt\nmatch layout with\n| Layout.Boxed -> ()\n| Prompt.Layout.TwoLine -> ()" } } };
    auto const results = files.check("/c/init.endo");
    REQUIRE(results.size() == 1);
    auto const text = testing::messages(results.front().diagnostics);
    CAPTURE(text);
    CHECK(text.contains("missing: "));
    CHECK(text.contains("Layout.SingleLine"));
}
