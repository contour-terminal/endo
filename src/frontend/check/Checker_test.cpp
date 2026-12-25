// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <random>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include <frontend/check/Checker.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/LinkedFileSystem_testing.hpp>
#include <frontend/check/NotLowered.hpp>
#include <frontend/check/Signatures.hpp>
#include <frontend/check/TestLimits.hpp>
#include <frontend/check/TestLowering.hpp>
#include <frontend/syntax/TestCorpus.hpp>
#include <frontend/syntax/TestPrograms.hpp>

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

    /// @return Another checker that sees copies of the same files.
    [[nodiscard]] Workspace withNewChecker() const
    {
        auto entries = std::vector<FileEntry> {};
        for (auto const& [path, content]: _contents)
            entries.push_back({ .path = path, .content = content });
        return Workspace { entries };
    }

    void write(std::string const& path, std::string const& content)
    {
        REQUIRE(_files.writeFile(path, content).has_value());
        _contents.insert_or_assign(path, content);
    }

    void remove(std::string const& path)
    {
        REQUIRE(_files.remove(path).has_value());
        _contents.erase(path);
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
    std::map<std::string, std::string> _contents; ///< What was written.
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
        text += std::format("{}{}\n", result.file, result.tree ? " tree" : "");
        for (auto const& diagnostic: result.diagnostics)
        {
            CHECK(diagnostic.file == result.file);
            text += std::format("  {}: {}\n", diagnostic.range.line, diagnostic.message);
        }
    }
    return text;
}

/// @return Each entry with its place, as `2:5 requires`.
[[nodiscard]] std::vector<std::string> placesOf(std::vector<Waiting> const& entries)
{
    return entries | std::views::transform([](Waiting const& entry) {
               return std::format("{}:{} {}{}{}",
                                  entry.range.line,
                                  entry.range.column,
                                  entry.word,
                                  entry.name.empty() ? "" : " ",
                                  entry.name);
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
        {
            ++clauses;
            if constexpr (requires { part.kind == syntax::ClauseKind::Decreases; })
                measures += part.kind == syntax::ClauseKind::Decreases ? 1 : 0;
        }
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
    std::size_t measures = 0; ///< Those of the clauses that are a `decreases`.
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

    void forgetFiles() override {}
};

} // namespace

TEST_CASE("Checker: a program and its modules in a fixed order")
{
    auto workspace = Workspace { {
        { .path = "/a.endo", .content = "uses console\nimport C\nimport A\nprintln (A.next (C.next 1))\n" },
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
    auto const result =
        resultOf("uses console\ntype Point = { x: i64 }\nlet p = { x = 1 }\nprintln p.x\n", "/init.endo");
    REQUIRE(result.tree);
    CHECK(typedtree::isSessionName(result.tree->moduleName()));
    CHECK(testing::mistakesOf(*result.tree).empty());
    CHECK(typedtree::toText(*result.tree).contains("(named \"session:file\" \"Point\")"));
}

TEST_CASE("Checker: a module is checked once and reported in every call")
{
    auto workspace = Workspace { {
        { .path = "/a.endo", .content = "import Lib\nprintln Lib.good\n" },
        { .path = "/b.endo", .content = "import Lib\nimport Other\nprintln (Lib.good + Other.n)\n" },
        { .path = "/Lib.endo", .content = "let good = 1\nlet wrong: i64 = \"a\"\n" },
        { .path = "/Other.endo", .content = "import Lib\nlet n = Lib.good\n" },
    } };
    auto const error = std::string { "  2: expected i64, got str\n" };
    auto const ofA = workspace.check("/a.endo");
    CHECK(summaryOf(ofA) == "/a.endo\n/Lib.endo\n" + error);
    CHECK(!ofA.front().isCorrect());
    CHECK(ofA.front().faultyModules == std::vector<std::string> { "/Lib.endo" });

    auto const ofB = workspace.check("/b.endo");
    CHECK(summaryOf(ofB) == "/b.endo\n/Lib.endo\n" + error + "/Other.endo\n");
    CHECK(ofB.front().faultyModules == std::vector<std::string> { "/Lib.endo" });
    CHECK(ofB.back().faultyModules == std::vector<std::string> { "/Lib.endo" });
    CHECK(workspace.checker().checkedModules() == 2);

    CHECK(summaryOf(workspace.check("/Lib.endo")) == "/Lib.endo\n" + error);
    CHECK(summaryOf(workspace.check("/a.endo")) == "/a.endo\n/Lib.endo\n" + error);
    CHECK(workspace.checker().checkedModules() == 2);
}

TEST_CASE("Checker: a tree that was made once is given to every program")
{
    auto workspace = Workspace { {
        { .path = "/a.endo", .content = "uses console\nimport Lib\nprintln Lib.n\n" },
        { .path = "/b.endo", .content = "uses console\nimport Lib\nprintln Lib.n\n" },
        { .path = "/Lib.endo", .content = "let n = 1\n" },
    } };
    auto const ofA = workspace.check("/a.endo");
    auto const ofB = workspace.check("/b.endo");
    CHECK(summaryOf(ofA) == "/a.endo tree\n/Lib.endo tree\n");
    CHECK(summaryOf(ofB) == "/b.endo tree\n/Lib.endo tree\n");
    CHECK(ofA.back().tree == ofB.back().tree);
}

TEST_CASE("Checker: a module with another text is another module")
{
    auto workspace = Workspace { {
        { .path = "/a.endo", .content = "uses console\nimport Lib\nprintln (Lib.n + 1)\n" },
        { .path = "/Lib.endo", .content = "let n = 1\n" },
    } };
    CHECK(summaryOf(workspace.check("/a.endo")) == "/a.endo tree\n/Lib.endo tree\n");
    workspace.write("/Lib.endo", "let n = \"a\"\n");
    auto const results = workspace.check("/a.endo");
    REQUIRE(results.size() == 2);
    CHECK(results.front().diagnostics.size() == 1);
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
          .content = "uses console\nimport Text\nimport Tools.Make\nimport Tools.Text\n"
                     "println (Tools.Text.read (Tools.Make.make \"a\"))\n"
                     "println (Text.read { Text.Line.text = 1 })\n" },
        { .path = "/p/wrong.endo",
          .content =
              "uses console\nimport Text\nimport Tools.Make\nprintln (Text.read (Tools.Make.make \"a\"))\n" },
        { .path = "/p/Text.endo", .content = number },
        { .path = "/p/Tools/Text.endo", .content = text },
        { .path = "/p/Tools/Make.endo",
          .content = "import Text\nlet make (s: str): Text.Line = { text = s }\n" },
        { .path = "/p/Tools/b.endo",
          .content = "uses console\nimport Make\nimport Text\nprintln (Text.read (Make.make \"a\"))\n" },
        { .path = "/q/c.endo",
          .content =
              "uses console\nimport Text\nlet l: Text.Line = { text = true }\nprintln (Text.read l)\n" },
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
        CHECK((results.front().tree != nullptr) != isWrong);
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
    // From here the circle closes in the other file.
    CHECK(summaryOf(workspace.check("/c.endo"))
          == "/c.endo\n/A.endo\n  1: circular import: B -> A -> B\n/B.endo\n");
    CHECK(summaryOf(workspace.check("/a.endo"))
          == "/a.endo\n/B.endo\n  1: circular import: A -> B -> A\n/A.endo\n");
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
}

TEST_CASE("Checker: a file that is no UTF-8")
{
    auto const bytes = GENERATE(as<std::string> {}, "let x = \xFF", "# \xE4\nlet = )", "\xFF\xFEl");
    auto workspace = Workspace { {
        { .path = "/a.endo", .content = "uses console\nimport Lib\nprintln (Lib.f 1)\n" },
        { .path = "/Lib.endo", .content = "let f (n: i64): i64 = n\n" + bytes },
    } };
    CHECK(summaryOf(workspace.check("/a.endo")) == "/a.endo\n/Lib.endo\n  2: this is not valid UTF-8\n");
    auto const results = workspace.check("/Lib.endo");
    REQUIRE(results.front().diagnostics.size() == 1);
    CHECK(summaryOf(results) == "/Lib.endo\n  2: this is not valid UTF-8\n");
    CHECK(results.front().diagnostics.front().hint == "save the file as UTF-8");

    // Nothing is listed from such a text, whatever it looks like.
    auto const withClause = resultOf("let f (n: i64): i64\n    requires n > 0\n  = n\n" + bytes);
    CHECK(withClause.waiting.empty());
    CHECK(withClause.manualResources.empty());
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
    CHECK(std::ranges::none_of(results, [](auto const& result) { return (result.tree != nullptr); }));
}

TEST_CASE("Checker: one mistake is one error, whoever finds it")
{
    /// A source, and the message about its only mistake.
    struct Mistake
    {
        std::string_view source;
        std::string_view message;
    };

    auto const [source, message] = GENERATE(values<Mistake>({
        { "let f (s: string): i64 = 1\nprintln (f \"a\")", "unknown type 'string'" },
        { "println $1", "'$1' is not available in files" },
        { "println $?", "'$?' is only available at the prompt" },
        { "println `date`", "backticks are not available in files" },
        { "println $HOME", "'$HOME' is not available in files" },
        { "let x = toText `date`\nprintln x", "backticks are not available in files" },
        { "if & echo a then println \"x\"", "a command in the head of" },
        { "while & echo a do\n    println \"x\"", "a command in the head of" },
        { "match & echo a with\n| Ok _ -> println \"x\"", "a command in the head of" },
        { "let f ...rest x = x\nprintln (f 1)", "it has to be the last one" },
        { "let x = -2 ** 2\nprintln x", "has two meanings" },
        { "let xs = [1, 2; 3]\nprintln xs", "not by both" },
        { "let use = 3", "found 'use'" },
        { "match 1 with\n| _ as _ -> println \"x\"", "a name after 'as', but found '_'" },
        { "let (y as _) = 2\nprintln y", "a name after 'as', but found '_'" },
        { "let f (y as _) = y + 1\nprintln (f 2)", "a name after 'as', but found '_'" },
        { "let v with\n    get, x = 1\nprintln v", "'get' has one parameter" },
        { "let v with\n    get as x = 1\nprintln v", "'get' has one parameter" },
        { "let v with\n    get () = 1\n    and set, x = ()\nprintln v", "'set' has one parameter" },
        { "let v with\n    foo () = 1\nprintln v", "expected 'get' or 'set'" },
        { "let v with\nprintln 1", "expected 'get' or 'set'" },
        { "let v with\n    get () = 1\n    and\nprintln v", "expected 'get' or 'set'" },
        { "let v with\n    get () = 1\n    and get () = 2\nprintln v", "already has a 'get'" },
        { "let mut v with\n    get () = 1\nprintln 1", "a property cannot be 'mut'" },
    }));
    CAPTURE(source);
    auto const results = resultOf(std::string { source } + '\n');
    for (auto const& diagnostic: results.diagnostics)
        UNSCOPED_INFO(diagnostic.range.line << ": " << diagnostic.message);
    REQUIRE(results.diagnostics.size() == 1);
    CHECK(results.diagnostics.front().message.contains(message));
}

TEST_CASE("Checker: a program can end anywhere")
{
    // What the parser could read of a wrong program is checked too, so its tree has to be as promised.
    for (auto const program: syntax::testing::Programs)
        for (auto const length: std::views::iota(std::size_t { 0 }, program.size()))
        {
            auto const source = std::string { program.substr(0, length) };
            CAPTURE(source);
            CHECK_NOTHROW(resultOf(source));
        }
}

TEST_CASE("Checker: names that nothing uses are a warning")
{
    /// A source, and the names that are reported, with a space behind each.
    struct Unused
    {
        std::string_view source;
        std::string_view names;
        std::string_view path = "/a.endo";
    };

    auto const sample = GENERATE(values<Unused>({
        { "let x = 42", "x " },
        { "let _x = 42", "" },
        { "uses console\nlet (x, y) = (1, 2)\nprintln x", "y " },
        { "let export X = 42", "" },
        { "let f (x: i64) (y: i64) = x", "" },
        { "let private f (x: i64) = x", "f " },
        { "uses console\nlet private f (x: i64) = x\nprintln (f 1)", "" },
        { "let f (x: i64): i64 = let y = 5 in x", "y " },
        { "let f (x: i64) =\n    let a = x\n    let b = a\n    x\nlet g (x: i64) =\n    let a = x\n    a",
          "b " },
        { "let f (x: i64) =\n    let a = x\n    let a = a + 1\n    a", "" },
        { "let f (x: i64) =\n    let a = x\n    fun () -> a", "" },
        { "uses console\nmodule M =\n    let private a = 1\n    let b = 2\nprintln M.b", "a " },
        { "let x = 1\nlet private y = 2", "y ", "/Lib.endo" },
        { "let x = 1", "", "/init.endo" },
        // It can be a result of the mistake.
        { "uses console\nlet total = 1\nprintln totl", "" },
    }));
    CAPTURE(sample.source);
    auto const result = resultOf(std::string { sample.source } + '\n', std::string { sample.path });
    auto names = std::string {};
    for (auto const& diagnostic: result.diagnostics)
        if (diagnostic.severity == Severity::Warning)
        {
            auto const name = diagnostic.message.substr(1, diagnostic.message.find('\'', 1) - 1);
            CHECK(diagnostic.message == std::format("'{}' is never used", name));
            names += name + ' ';
        }
    CHECK(names == sample.names);
}

TEST_CASE("Checker: a '.endoi' beside a module is a warning at the import")
{
    auto workspace = Workspace { {
        { .path = "/a.endo", .content = "uses console\nimport Lib\nprintln (Lib.f 1)\n" },
        { .path = "/Lib.endo", .content = "let f (n: i64): i64 = n\n" },
        { .path = "/Lib.endoi", .content = "val g : i64 -> i64\n" },
    } };
    auto const results = workspace.check("/a.endo");
    CHECK(
        summaryOf(results)
        == "/a.endo tree\n  2: 'Lib.endoi' is not read, and not compared with the module\n/Lib.endo tree\n");

    // One that the command has written belongs there.
    workspace.write("/Lib.endoi", std::format("{}\n\nval f : (n: i64) -> i64\n", SignatureHeader));
    CHECK(summaryOf(workspace.check("/a.endo")) == "/a.endo tree\n/Lib.endo tree\n");
}

TEST_CASE("Checker: a warning does not prevent the tree")
{
    auto const result = resultOf(
        "uses console\nlet f (n: i64): i64 =\n    match n with\n    | _ -> 1\n    | 2 -> 3\nprintln (f 1)\n");
    REQUIRE(result.diagnostics.size() == 1);
    CHECK(result.diagnostics.front().severity == Severity::Warning);
    CHECK(result.isCorrect());
    CHECK(result.tree);
}

TEST_CASE("Checker: what is not checked is listed with its place")
{
    auto const result = resultOf("uses none\n"
                                 "type Port = i64 where self > 0\n"
                                 "let half (n: i64 where self > 0): i64 uses none\n"
                                 "    requires n > 0\n"
                                 "    ensures result > 0\n"
                                 "    =\n"
                                 "    assert n > 0\n"
                                 "    assume n > 1 because \"b\"\n"
                                 "    n\n"
                                 "let call (f: i64 -> i64 uses net) = f 1\n"
                                 "let all (xs: option<(i64 where self > 0)>) = xs\n");
    for (auto const& diagnostic: result.diagnostics)
        UNSCOPED_INFO(diagnostic.range.line << ": " << diagnostic.message);
    CHECK(result.diagnostics.empty());
    // The conditions have marks in the tree; only this one is a condition that nobody looks at.
    CHECK(placesOf(result.waiting) == std::vector<std::string> { "11:32 where" });
    REQUIRE(result.tree);
    auto const kinds =
        result.tree->marks() | std::views::transform(&typedtree::Mark::kind) | std::ranges::to<std::vector>();
    using enum typedtree::MarkKind;
    CHECK(kinds == std::vector { Requires, Requires, Assert, Assume, Ensures });
}

TEST_CASE("Checker: what waits for a proof once it is known what ends")
{
    auto const source = std::string { "uses console, process\n"
                                      "let mut n = 9\n"
                                      "while n > 0 do\n"
                                      "    n <- n - 1\n"
                                      "let rec down (n: i64): i64\n"
                                      "    requires n >= 0\n"
                                      "    decreases n\n"
                                      "  = if n > 0 then down (n / 2) else 0\n"
                                      "println (down 9)\n"
                                      "let rec forever (n: i64): i64\n"
                                      "    uses diverge\n"
                                      "  = forever n\n"
                                      "let private _go () = forever 1\n" };
    auto files = InMemoryFileSystem {};
    auto loader = FileModuleSource { files, {} };
    auto const with = [&](EffectChecks effects) {
        return Checker { builtInLibrary().catalogue, loader, effects }.check(source, "/a.endo").front();
    };
    auto const on = with(EffectChecks::On);
    CHECK(placesOf(on.waiting) == std::vector<std::string> { "3:1 loop", "5:9 recursion down" });
    auto const isDeclared = [](EffectUse const& use) {
        return std::format("{}:{} {}{}",
                           use.range.line,
                           use.range.column,
                           toString(typedtree::EffectSet { use.effect }),
                           use.origin == EffectOrigin::Declared ? " declared" : "");
    };
    CHECK((on.unlimitedEffects | std::views::transform(isDeclared) | std::ranges::to<std::vector>())
          == std::vector<std::string> {
              "1:1 process declared", "11:5 diverge declared", "12:5 diverge", "13:22 diverge" });

    // Nobody has looked for loops, so the measure is what is left to say.
    auto const off = with(EffectChecks::Off);
    CHECK(placesOf(off.waiting) == std::vector<std::string> { "7:5 decreases" });
    CHECK((off.unlimitedEffects | std::views::transform(isDeclared) | std::ranges::to<std::vector>())
          == std::vector<std::string> { "1:1 process declared", "11:5 diverge declared" });
}

TEST_CASE("Checker: a command has a tree and is not listed as not checked")
{
    auto const result = resultOf("uses process\n& git status\nprintln \"a\"\n");
    CHECK(result.isCorrect());
    CHECK(result.waiting.empty());
    CHECK(result.notSupported.empty());
    CHECK(result.tree);
}

TEST_CASE("Checker: a file that needs what is not supported yet has no tree and no error")
{
    auto const result = resultOf(testing::sourceBeyondALimit());
    CHECK(result.diagnostics.empty());
    CHECK(result.isCorrect());
    CHECK(!result.tree);
    REQUIRE(result.notSupported.size() == 1);
    CHECK(result.notSupported.front().what.starts_with(NotLoweredPrefix));
    CHECK(result.notSupported.front().range.line == 2);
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
        { .path = "/a.endo", .content = "uses console\nimport Lib\nimport Bad\nprintln Lib.n\n" },
        { .path = "/b.endo", .content = "uses console\nimport Lib\nprintln Lib.n\n" },
        { .path = "/Lib.endo", .content = "let n = 1\n" },
        { .path = "/Bad.endo", .content = "let n: i64 = \"a\"\n" },
    } };
    CHECK(workspace.examine("/a.endo").faultyModules.size() == 1);
    CHECK(summaryOf(workspace.check("/b.endo")) == "/b.endo tree\n/Lib.endo tree\n");
    auto const ofA = std::string { "/a.endo\n/Lib.endo tree\n/Bad.endo\n  1: expected i64, got str\n" };
    CHECK(summaryOf(workspace.check("/a.endo")) == ofA);
    // Each was examined, and checked once more for its tree; nothing after that.
    CHECK(workspace.checker().checkedModules() == 4);
    CHECK(workspace.examine("/a.endo").faultyModules.size() == 1);
    CHECK(summaryOf(workspace.check("/a.endo")) == ofA);
    CHECK(workspace.checker().checkedModules() == 4);
}

TEST_CASE("Checker: only the latest text of a file is kept")
{
    auto workspace = Workspace { {
        { .path = "/a.endo",
          .content = "uses console\nimport Top\nimport Other\nprintln (Top.n + Other.n)\n" },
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
    workspace.write("/Lib.endo", "let n = 0\n");
    CHECK(summaryOf(workspace.check("/a.endo"))
          == "/a.endo tree\n/Lib.endo tree\n/Mid.endo tree\n/Top.endo tree\n/Other.endo tree\n");
    CHECK(workspace.checker().keptModules() == 4);
}

TEST_CASE("Checker: an error is reported whatever was reported before")
{
    auto const good = std::string { "let f (n: i64): i64 = n\n" };
    auto const takesText = std::string { "let f (n: str): i64 = 1\n" };
    auto const takesBool = std::string { "let f (n: bool): i64 = 1\n" };
    auto const wrongText = std::string { "/A.endo 2 expected str, got i64\n" };
    auto const wrongBool = std::string { "/A.endo 2 expected bool, got i64\n" };
    auto workspace = Workspace { {
        { .path = "/a.endo", .content = "uses console\nimport A\nprintln (A.g 1)\n" },
        { .path = "/A.endo", .content = "import B\nlet g (n: i64): i64 = B.f n\n" },
    } };
    // B has no error itself, but A has one because of it.
    auto const errorsOf = [&](std::string const& path) {
        auto messages = std::string {};
        for (auto const& result: workspace.check(path))
            for (auto const& diagnostic: result.diagnostics)
                messages += std::format("{} {} {}\n", result.file, diagnostic.range.line, diagnostic.message);
        return messages;
    };

    SECTION("the import breaks, is repaired and breaks again")
    {
        for (auto const& [text, expected]: std::vector<std::pair<std::string, std::string>> {
                 { good, "" },
                 { takesText, wrongText },
                 { takesText, wrongText },
                 { good, "" },
                 { takesText, wrongText },
                 { takesBool, wrongBool },
             })
        {
            workspace.write("/B.endo", text);
            CHECK(errorsOf("/a.endo") == expected);
        }
    }
    SECTION("the module was checked for itself before")
    {
        workspace.write("/B.endo", takesText);
        CHECK(errorsOf("/A.endo") == wrongText);
        workspace.write("/B.endo", good);
        CHECK(errorsOf("/A.endo").empty());
        workspace.write("/B.endo", takesText);
        CHECK(errorsOf("/a.endo") == wrongText);
        workspace.write("/B.endo", takesBool);
        CHECK(errorsOf("/A.endo") == wrongBool);
        workspace.write("/B.endo", takesText);
        CHECK(errorsOf("/a.endo") == wrongText);
    }
    SECTION("another file takes the place of the import")
    {
        workspace.write("/lib/B.endo", good);
        CHECK(errorsOf("/a.endo").empty());
        workspace.write("/B.endo", takesText);
        CHECK(errorsOf("/a.endo") == wrongText);
        workspace.remove("/B.endo");
        CHECK(errorsOf("/a.endo").empty());
        workspace.write("/B.endo", takesText);
        CHECK(errorsOf("/a.endo") == wrongText);
        workspace.write("/lib/B.endo", takesText);
        workspace.remove("/B.endo");
        CHECK(errorsOf("/a.endo") == wrongText);
        workspace.write("/B.endo", takesBool);
        CHECK(errorsOf("/a.endo") == wrongBool);
    }
}

TEST_CASE("Checker: an error of a module behind links is there once in each call")
{
    auto const program = std::string { "import M\nprintln M.n\n" };
    auto const files = testing::LinkedFileSystem {
        { { .path = "/p/a.endo", .content = program },
          { .path = "/p/b.endo", .content = program },
          { .path = "/q/a.endo", .content = program },
          { .path = "/q/b.endo", .content = program },
          { .path = "/p/New.endo", .content = "let n = 1\n" },
          { .path = "/real/M.endo", .content = "import New\nlet n = 1\nlet w: i64 = \"a\"\n" } },
        { { .path = "/p/M.endo", .target = "/real/M.endo" },
          { .path = "/q/M.endo", .target = "/real/M.endo" } }
    };
    auto source = FileModuleSource { files, {} };
    auto checker = Checker { Catalogue::builtIn(), source };
    for (auto const* const path: { "/q/a.endo", "/p/a.endo", "/q/b.endo", "/p/b.endo" })
    {
        CAPTURE(path);
        auto lines = std::vector<uint32_t> {};
        for (auto const& result: checker.check(files.readFile(path).value(), path))
            for (auto const& diagnostic: result.diagnostics)
                if (diagnostic.severity == Severity::Error)
                    lines.push_back(diagnostic.range.line);
        // Only next to one of the links there is a module New.
        auto const hasNew = std::string_view { path }.starts_with("/p/");
        CHECK(lines == (hasNew ? std::vector<uint32_t> { 3 } : std::vector<uint32_t> { 1, 3 }));
    }
    // M with New and without it, and New.
    CHECK(checker.checkedModules() == 3);
}

TEST_CASE("Checker: files that come and go")
{
    auto workspace = Workspace { {
        { .path = "/a.endo", .content = "uses console\nimport A\nprintln A.n\n" },
        { .path = "/A.endo", .content = "import New\nlet n = New.n\n" },
    } };
    auto const summary = [&] {
        auto results = workspace.check("/a.endo");
        for (auto& result: results) // without the note on where it was looked for
            std::erase_if(result.diagnostics,
                          [](Diagnostic const& each) { return each.severity == Severity::Note; });
        return summaryOf(results);
    };
    auto const missing = std::string { "/a.endo\n/A.endo\n  1: there is no module 'New'\n" };
    CHECK(summary() == missing);
    CHECK(summary() == missing);
    for (auto const round: std::views::iota(0, 2))
    {
        CAPTURE(round);
        workspace.write("/New.endo", "let n = 1\n");
        CHECK(workspace.examine("/a.endo").faultyModules.empty());
        CHECK(summary() == "/a.endo tree\n/New.endo tree\n/A.endo tree\n");
        workspace.remove("/New.endo");
        CHECK(summary() == missing);
    }
    // A with New and without it, and New itself.
    CHECK(workspace.checker().keptModules() == 3);
}

TEST_CASE("Checker: nothing stays of a module that was no UTF-8")
{
    auto workspace = Workspace { {
        { .path = "/a.endo", .content = "uses console\nimport A\nprintln A.n\n" },
        { .path = "/A.endo", .content = "import B\nlet n = B.n\n" },
        { .path = "/B.endo", .content = "let n = \xFF\n" },
    } };
    CHECK(workspace.examine("/a.endo").faultyModules == std::vector<std::string> { "/B.endo" });
    CHECK(workspace.checker().keptModules() == 2);
    workspace.write("/B.endo", "let n = 1\n");
    CHECK(workspace.examine("/a.endo").faultyModules.empty());
    CHECK(workspace.checker().keptModules() == 2);
}

TEST_CASE("Checker: after any changes the results are those of a new Checker")
{
    auto const texts = std::vector<std::pair<std::string, std::vector<std::string>>> {
        { "/a.endo",
          { "import A\nimport B\nlet x = A.g 1\nprintln x\n",
            "import C\nlet x = C.v\nprintln x\n",
            "import A\nimport Gone\nlet x: str = A.g 1\n",
            "import B\nlet x = B.make 1\nlet y: B.T = x\n" } },
        { "/b.endo", { "import B\nimport C\nlet x = B.f 1\nprintln x\n", "import A\nlet x = A.g 2\n" } },
        { "/A.endo",
          { "import B\nlet g (n: i64): i64 = B.f n\n",
            "import C\nlet g (n: i64): i64 = C.v + n\n",
            "let g (n: i64): i64 = n / 2\n",
            "import B\nlet g (n: i64): B.T = B.make n\n",
            "let g = )\n" } },
        { "/B.endo",
          { "type T = { a: i64 }\nlet f (n: i64): i64 = n\nlet make (n: i64): T = { a = n }\n",
            "type T = { a: str }\nlet f (n: str): i64 = 1\nlet make (n: i64): T = { a = \"x\" }\n",
            "import C\ntype T = { a: i64 }\nlet f (n: i64): i64 = C.v\nlet make (n: i64): T = { a = C.v }\n",
            "import A\nlet f (n: i64): i64 = A.g n\n",
            "let f = \xFF\n",
            "import B\nlet f (n: i64): i64 = n\n" } },
        { "/C.endo",
          { "let v = 1\n",
            "let v = \"s\"\n",
            "import B\nlet v = B.f 1\n",
            "let v: i64 = true\n",
            "import A\nlet v = 3\n" } },
    };
    auto const describe = [](std::span<Diagnostic const> diagnostics) {
        auto text = std::string {};
        for (auto const& each: diagnostics)
            text += std::format("{}:{}:{} {}\n", each.file, each.range.line, each.range.column, each.message);
        return text;
    };
    auto const describeExamined = [&](ExaminedFile const& file) {
        auto text = describe(file.diagnostics);
        for (auto const& name: file.faultyModules)
            text += std::format("faulty {}\n", name);
        for (auto const& module: file.modules.modules)
            text += std::format("{}\n{}", module.name, describe(module.diagnostics.all()));
        auto const types = file.typed.exports | std::views::transform([](auto const& each) {
                               return std::pair { each.first, toString(each.second) };
                           })
                           | std::ranges::to<std::map>();
        for (auto const& [name, type]: types)
            text += std::format("{}: {}\n", name, type);
        return text;
    };
    auto const describeChecked = [&](CheckResult const& result) {
        auto text = std::format("{}\n{}", result.file, describe(result.diagnostics));
        for (auto const& name: result.faultyModules)
            text += std::format("faulty {}\n", name);
        return text + (result.tree ? typedtree::toText(*result.tree) : "no tree");
    };

    auto const seed = GENERATE(range(uint32_t { 0 }, uint32_t { 6 }));
    CAPTURE(seed);
    auto entries = std::vector<FileEntry> {};
    for (auto const& [path, versions]: texts)
        entries.push_back({ .path = path, .content = versions.front() });
    auto workspace = Workspace { entries };
    auto random = std::minstd_rand { seed + 1 };
    for (auto const step: std::views::iota(0, 30))
    {
        CAPTURE(step);
        auto const& [path, versions] = texts.at(random() % texts.size());
        workspace.write(path, versions.at(random() % versions.size()));
        auto const* const asked = random() % 2 == 0 ? "/a.endo" : "/b.endo";
        CAPTURE(path, asked);
        auto fresh = workspace.withNewChecker();
        if (random() % 2 == 0)
        {
            CHECK(describeExamined(workspace.examine(asked)) == describeExamined(fresh.examine(asked)));
            continue;
        }
        auto const results = workspace.check(asked);
        auto const expected = fresh.check(asked);
        CHECK(std::ranges::equal(results, expected, {}, describeChecked, describeChecked));
        for (auto const& result: results)
        {
            // Without a tree there is an error, in the file or in a module that it needs.
            CAPTURE(result.file);
            auto const hasError = [&](CheckResult const& other) {
                return std::ranges::contains(other.diagnostics, Severity::Error, &Diagnostic::severity);
            };
            CHECK((result.tree != nullptr) != (hasError(result) || !result.faultyModules.empty()));
            for (auto const& name: result.faultyModules)
            {
                auto const faulty = std::ranges::find(results, name, &CheckResult::file);
                CHECK((faulty != results.end() && hasError(*faulty)));
            }
        }
    }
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
        auto const warnings = syntax::testing::valuesOf(program, "# expect-warning:");
        for (auto const& message: warnings)
            CHECK(found.contains(message));
        // Many programs are only about how a value is computed.
        if (!hasMistake)
            CHECK(std::ranges::all_of(result.diagnostics, [&](Diagnostic const& diagnostic) {
                return diagnostic.message.ends_with("' is never used")
                       || std::ranges::any_of(warnings, [&](std::string const& warning) {
                              return diagnostic.message.contains(warning);
                          });
            }));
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
        for (auto const& entry: result.waiting)
            ++listed[entry.word];
        CHECK(!listed.contains("uses"));
        // These have a check that needs a proof, like others.
        for (auto const* const word: { "requires", "ensures", "invariant", "assert", "assume" })
            CHECK(!listed.contains(word));
        // One that is not needed, since only a part of a value is passed on, waits for nothing.
        CHECK(listed["decreases"] <= counter.measures);
        // Most have a function that checks them.
        CHECK(listed["where"] <= counter.conditions);
        CHECK(!listed.contains("command"));
        CHECK(std::ranges::is_sorted(result.waiting, {}, &Waiting::range));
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
        CHECK((result.tree != nullptr) == (result.isCorrect() && result.notSupported.empty()));
    }
    CHECK(trees > 140);
    CHECK(total.uses > 0);
    CHECK(total.clauses > 0);
    CHECK(total.commands > 0);
    CHECK(total.claims > 0);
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
    auto files = Workspace { { FileEntry { .path = "/c/init.endo", .content = "uses state\n" + set },
                               FileEntry { .path = "/c/completers/a.endo", .content = set },
                               FileEntry { .path = "/c/completers/b.endo",
                                           .content = "uses state\nlet x = Prompt.spacing" },
                               FileEntry { .path = "/c/script.endo", .content = set } } };
    auto const messagesOf = [&](std::string const& path) {
        auto const results = files.check(path);
        REQUIRE(results.size() == 1);
        CHECK((results.front().tree != nullptr) == results.front().diagnostics.empty());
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

TEST_CASE("Checker: whose the values are that a function of another module gives")
{
    auto workspace = Workspace { {
        { .path = "/Lib.endo",
          .content = "let openIt (p: str): result<FileHandle, str> = File.open p \"r\"\n"
                     "let kept (h: FileHandle): option<FileHandle> = Some h\n"
                     "let either (c: bool) (h: FileHandle): result<FileHandle, str> =\n"
                     "    if c then Ok h else openIt \"a\"\n" },
    } };
    auto const examine = [&](std::string_view arm) {
        workspace.write(
            "/main.endo",
            std::format("import Lib\nlet f (g: FileHandle): bool =\n    match {} -> (File.readLine h).isOk\n"
                        "    | _ -> false\n",
                        arm));
        return workspace.examine("/main.endo");
    };
    auto const closed = [](ExaminedFile const& file) {
        return std::ranges::fold_left(
            file.ownership.arms | std::views::values,
            std::size_t { 0 },
            [](std::size_t sum, ArmEnd const& end) { return sum + end.finishes.size(); });
    };
    auto const isNew = examine("Lib.openIt \"a\" with\n    | Ok h");
    CHECK(isNew.diagnostics.empty());
    CHECK(closed(isNew) == 1);
    auto const isGiven = examine("Lib.kept g with\n    | Some h");
    CHECK(isGiven.diagnostics.empty());
    CHECK(closed(isGiven) == 0);
    auto const isUnsure = examine("Lib.either true g with\n    | Ok h");
    REQUIRE(isUnsure.diagnostics.size() == 1);
    CHECK(isUnsure.diagnostics.front().message == "nobody is known to close 'h'");
    CHECK(closed(isUnsure) == 0);
}
