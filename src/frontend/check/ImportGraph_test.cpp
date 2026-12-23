// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <initializer_list>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/check/ImportGraph.hpp>
#include <frontend/check/LinkedFileSystem_testing.hpp>
#include <frontend/syntax/Parser.hpp>

using namespace endo::frontend;
using core::platform::testing::InMemoryFileSystem;
using endo::frontend::testing::LinkedFileSystem;

namespace
{

/// A file with what was loaded for it.
struct Program
{
    Diagnostics diagnostics;
    ImportGraph graph;
};

/// Loads what a file of a file system imports. Modules are also looked for in `/lib`.
[[nodiscard]] Program load(core::platform::FileSystem const& files, std::string const& path)
{
    auto program = Program { .diagnostics = Diagnostics { path }, .graph = {} };
    auto source = FileModuleSource { files, { "/lib" } };
    auto const file = syntax::parse(files.readFile(path).value(), path, program.diagnostics);
    program.graph = loadImports(file, path, source, program.diagnostics);
    return program;
}

/// Does the same with files in memory.
[[nodiscard]] Program load(std::initializer_list<core::platform::testing::FileEntry> files,
                           std::string const& path)
{
    return load(InMemoryFileSystem { files }, path);
}

/// The names of the modules in their order.
[[nodiscard]] std::string orderOf(Program const& program)
{
    auto text = std::string {};
    for (auto const& module: program.graph.modules)
        text += std::format("{}{}", text.empty() ? "" : " ", module.name);
    return text;
}

/// What a file imports, each as `name=module`.
[[nodiscard]] std::string importsOf(Program const& program, ModuleImports const& imports)
{
    auto text = std::string {};
    for (auto const& [name, index]: imports)
        text += std::format("{}{}={}", text.empty() ? "" : " ", name, program.graph.modules.at(index).name);
    return text;
}

void append(std::string& text, std::span<Diagnostic const> diagnostics)
{
    for (auto const& diagnostic: diagnostics)
        text += std::format("{}:{}:{}: {}{}{}\n",
                            diagnostic.file,
                            diagnostic.range.line,
                            diagnostic.range.column,
                            diagnostic.message,
                            diagnostic.hint.empty() ? "" : "; ",
                            diagnostic.hint);
}

/// All that was reported, first for the file, then for the modules in their order.
[[nodiscard]] std::string reported(Program const& program)
{
    auto text = std::string {};
    append(text, program.diagnostics.all());
    for (auto const& module: program.graph.modules)
        append(text, module.diagnostics.all());
    return text;
}

constexpr auto CircularHint =
    std::string_view { "put what they need from each other into a module that imports neither" };

} // namespace

TEST_CASE("ImportGraph: a file without imports needs no module", "[frontend][modules]")
{
    auto const program = load({ { .path = "/p/a.endo", .content = "let x = 1" } }, "/p/a.endo");
    CHECK(program.graph.modules.empty());
    CHECK(program.graph.imports.empty());
    CHECK(reported(program).empty());
}

TEST_CASE("ImportGraph: dependencies come first, otherwise the import lines give the order",
          "[frontend][modules]")
{
    auto const program = load({ { .path = "/p/a.endo", .content = "import C\nimport A\nimport B\nimport C" },
                                { .path = "/p/A.endo", .content = "import D\nimport B" },
                                { .path = "/p/B.endo", .content = "import D\nlet b = 1" },
                                { .path = "/p/C.endo", .content = "let c = 1" },
                                { .path = "/p/D.endo", .content = "let d = 1" } },
                              "/p/a.endo");
    CHECK(reported(program).empty());
    CHECK(orderOf(program) == "C D B A");
    CHECK(importsOf(program, program.graph.imports) == "A=A B=B C=C");
    REQUIRE(program.graph.modules.size() == 4);
    CHECK(importsOf(program, program.graph.modules.at(3).imports) == "B=B D=D");
    CHECK(program.graph.modules.at(2).source == "import D\nlet b = 1");
    CHECK(program.graph.modules.at(2).file.statements.size() == 2);
    CHECK(program.graph.modules.at(2).file.name == "/p/B.endo");
}

TEST_CASE("ImportGraph: imports of inline modules count, those in functions do not", "[frontend][modules]")
{
    auto const program =
        load({ { .path = "/p/a.endo",
                 .content = "module M =\n    module N =\n        import A\n        let x = 1\nlet f () =\n"
                            "    import Missing\n    1" },
               { .path = "/p/A.endo", .content = "let a = 1" } },
             "/p/a.endo");
    CHECK(reported(program).empty());
    CHECK(orderOf(program) == "A");
}

TEST_CASE("ImportGraph: a file under two names is one module", "[frontend][modules]")
{
    auto const files =
        InMemoryFileSystem { { .path = "/p/a.endo", .content = "import Tools.A\nimport Tools.Text" },
                             { .path = "/p/b.endo", .content = "import Tools.Text\nimport Tools.A" },
                             { .path = "/p/Tools/A.endo", .content = "import Text" },
                             { .path = "/p/Tools/Text.endo", .content = "let t = )" } };
    for (auto const* const path: { "/p/a.endo", "/p/b.endo" })
    {
        INFO(path);
        auto const program = load(files, path);
        CHECK(orderOf(program) == "Tools.Text Tools.A");
        CHECK(importsOf(program, program.graph.imports) == "Tools.A=Tools.A Tools.Text=Tools.Text");
        REQUIRE(program.graph.modules.size() == 2);
        CHECK(importsOf(program, program.graph.modules.at(1).imports) == "Text=Tools.Text");
        // The error in it is there once, under its own file.
        CHECK(program.diagnostics.all().empty());
        CHECK(program.graph.modules.at(1).diagnostics.all().empty());
        REQUIRE(program.graph.modules.at(0).diagnostics.all().size() == 1);
        CHECK(program.graph.modules.at(0).diagnostics.all().front().file == "/p/Tools/Text.endo");
    }
}

TEST_CASE("ImportGraph: two modules cannot have the same name", "[frontend][modules]")
{
    auto const program = load({ { .path = "/p/a.endo", .content = "import Text\nimport B" },
                                { .path = "/p/Text.endo", .content = "let t = 1" },
                                { .path = "/lib/B.endo", .content = "import Text" },
                                { .path = "/lib/Text.endo", .content = "let t = 2" } },
                              "/p/a.endo");
    CHECK(orderOf(program) == "Text B");
    CHECK(reported(program)
          == "/lib/B.endo:1:8: this program has two modules 'Text'; rename '/p/Text.endo' or "
             "'/lib/Text.endo'\n");
}

TEST_CASE("ImportGraph: modules of the same name in different folders", "[frontend][modules]")
{
    auto const program = load({ { .path = "/p/a.endo", .content = "import Text\nimport Tools.A" },
                                { .path = "/p/Text.endo", .content = "let t = 1" },
                                { .path = "/p/Tools/A.endo", .content = "import Text\nimport L" },
                                { .path = "/p/Tools/Text.endo", .content = "let t = 2" },
                                { .path = "/lib/L.endo", .content = "let l = 2" } },
                              "/p/a.endo");
    CHECK(reported(program).empty());
    CHECK(orderOf(program) == "Text Tools.Text L Tools.A");
}

TEST_CASE("ImportGraph: a circular import names the whole chain", "[frontend][modules]")
{
    SECTION("behind the file")
    {
        auto const program = load({ { .path = "/p/a.endo", .content = "import X\nimport C" },
                                    { .path = "/p/X.endo", .content = "import T.A" },
                                    { .path = "/p/T/A.endo", .content = "let a = 1\nimport B" },
                                    { .path = "/p/T/B.endo", .content = "import C" },
                                    { .path = "/p/T/C.endo", .content = "import A" },
                                    { .path = "/p/C.endo", .content = "let c = 1" } },
                                  "/p/a.endo");
        CHECK(
            reported(program)
            == std::format("/p/T/C.endo:1:8: circular import: T.A -> T.B -> T.C -> T.A; {}\n", CircularHint));
        CHECK(orderOf(program) == "T.C T.B T.A X C");
        CHECK(program.graph.modules.at(0).imports.empty());
    }
    SECTION("through the file")
    {
        auto const program = load({ { .path = "/p/A.endo", .content = "import B" },
                                    { .path = "/p/B.endo", .content = "import A" } },
                                  "/p/./A.endo");
        CHECK(reported(program)
              == std::format("/p/B.endo:1:8: circular import: A -> B -> A; {}\n", CircularHint));
        CHECK(orderOf(program) == "B");
    }
    SECTION("of the file itself")
    {
        auto const program = load({ { .path = "/p/A.endo", .content = "import A" } }, "/p/A.endo");
        CHECK(reported(program) == "/p/A.endo:1:8: the module 'A' imports itself; remove this line\n");
        CHECK(program.graph.modules.empty());
    }
}

TEST_CASE("ImportGraph: a failed import is reported at its line", "[frontend][modules]")
{
    auto const program = load({ { .path = "/p/a.endo", .content = "import A\nimport Nope\nimport T.run" },
                                { .path = "/p/A.endo", .content = "\nimport b" },
                                { .path = "/p/T/run.endo", .content = "" } },
                              "/p/a.endo");
    CHECK(reported(program)
          == "/p/a.endo:2:8: there is no module 'Nope'\n"
             "/p/a.endo:2:8: searched for: /p/Nope.endo, /lib/Nope.endo\n"
             "/p/a.endo:3:8: 'T.run' is a script and cannot be imported; put what both files need into a "
             "module, a file with a name such as 'Tools.endo'\n");
    CHECK(importsOf(program, program.graph.imports) == "A=A");
    CHECK(program.diagnostics.all()[1].severity == Severity::Note);
}

TEST_CASE("ImportGraph: imports can be deep and many", "[frontend][modules]")
{
    constexpr auto Count = 20'000;
    auto files = InMemoryFileSystem {};
    auto const pathOf = [](int number) {
        return std::format("/p/M{}.endo", number);
    };
    auto all = std::string {};
    for (auto const number: std::views::iota(0, Count))
    {
        files.addFile(pathOf(number),
                      number + 1 < Count ? std::format("import M{}", number + 1) : "let x = 1");
        all += std::format("import M{}\n", number);
    }
    files.addFile("/p/a.endo", all);
    auto const program = load(files, "/p/a.endo");
    CHECK(program.diagnostics.all().empty());
    REQUIRE(program.graph.modules.size() == static_cast<std::size_t>(Count));
    CHECK(program.graph.modules.front().name == std::format("M{}", Count - 1));
    CHECK(program.graph.modules.back().name == "M0");
    CHECK(program.graph.imports.size() == static_cast<std::size_t>(Count));

    // The last one closes a circle.
    files.addFile(pathOf(Count - 1), "import M0");
    auto const circular = load(files, "/p/a.endo");
    REQUIRE(circular.graph.modules.size() == static_cast<std::size_t>(Count));
    CHECK(circular.graph.modules.front().diagnostics.all().size() == 1);
}

TEST_CASE("ImportGraph: the file itself does not take the name of a module", "[frontend][modules]")
{
    struct Sample
    {
        std::string_view path;
        std::string_view name;
        std::string_view order;
    };

    auto const files = InMemoryFileSystem {
        { .path = "/p/Deploy", .content = "import Deploy" },
        { .path = "/p/Deploy.sh", .content = "import Deploy" },
        { .path = "/p/Deploy.old.endo", .content = "import Deploy" },
        { .path = "/p/init.endo", .content = "import Deploy" },
        { .path = "/p/Deploy.endo", .content = "let d = 1" },
        { .path = "/p/main.endo", .content = "import Tools.A" },
        { .path = "/p/Tools/A.endo", .content = "import L" },
        { .path = "/lib/L.endo", .content = "import A" },
        { .path = "/lib/A.endo", .content = "let a = 1" },
    };
    auto const samples = std::to_array<Sample>({
        { .path = "/p/Deploy", .name = "", .order = "Deploy" },
        { .path = "/p/Deploy.sh", .name = "", .order = "Deploy" },
        { .path = "/p/Deploy.old.endo", .name = "", .order = "Deploy" },
        { .path = "/p/init.endo", .name = "", .order = "Deploy" },
        { .path = "/p/Deploy.endo", .name = "Deploy", .order = "" },
        { .path = "/p/main.endo", .name = "", .order = "A L Tools.A" },
        { .path = "/p/Tools/A.endo", .name = "./A", .order = "A L" },
    });
    for (auto const& sample: samples)
    {
        INFO(sample.path);
        auto const program = load(files, std::string { sample.path });
        CHECK(reported(program).empty());
        CHECK(program.graph.name == sample.name);
        CHECK(orderOf(program) == sample.order);
    }
}

TEST_CASE("ImportGraph: the prompt imports from the current folder", "[frontend][modules]")
{
    auto files = InMemoryFileSystem { { .path = "/p/A.endo", .content = "let a = 1" },
                                      { .path = "/Up.endo", .content = "let u = 1" } };
    files.setCurrentPath("/p");
    for (auto const* const path: { "", "./" })
    {
        INFO(path);
        auto diagnostics = Diagnostics { "prompt" };
        auto source = FileModuleSource { files, {} };
        auto const file = syntax::parse("import A\nimport Up", "prompt", diagnostics);
        auto const graph = loadImports(file, path, source, diagnostics);
        CHECK(graph.imports.contains("A"));
        CHECK_FALSE(graph.imports.contains("Up"));
        CHECK(graph.name.empty());
    }
}

TEST_CASE("ImportGraph: modules around links", "[frontend][modules]")
{
    SECTION("each file is linked on its own")
    {
        auto const program =
            load(LinkedFileSystem { { { .path = "/store1/init.endo", .content = "import Hosts" },
                                      { .path = "/store2/Hosts.endo", .content = "import Names" },
                                      { .path = "/store3/Names.endo", .content = "let n = 1" } },
                                    { { .path = "/conf/init.endo", .target = "/store1/init.endo" },
                                      { .path = "/conf/Hosts.endo", .target = "/store2/Hosts.endo" },
                                      { .path = "/conf/Names.endo", .target = "/store3/Names.endo" } } },
                 "/conf/init.endo");
        CHECK(reported(program).empty());
        CHECK(orderOf(program) == "Names Hosts");
    }
    SECTION("a linked script finds what is next to the real one")
    {
        auto const program =
            load(LinkedFileSystem { { { .path = "/p/deploy.endo", .content = "import A" },
                                      { .path = "/p/A.endo", .content = "import B" },
                                      { .path = "/p/B.endo", .content = "let b = 1" } },
                                    { { .path = "/bin/deploy", .target = "/p/deploy.endo" } } },
                 "/bin/deploy");
        CHECK(reported(program).empty());
        CHECK(orderOf(program) == "B A");
    }
    SECTION("a file in both places is one module")
    {
        auto const program = load(
            LinkedFileSystem { { { .path = "/p/a.endo", .content = "import Real\nimport Link\nimport Text" },
                                 { .path = "/p/real/Real.endo", .content = "import Text" },
                                 { .path = "/p/real/Text.endo", .content = "let t = 1" } },
                               { { .path = "/p/Real.endo", .target = "/p/real/Real.endo" },
                                 { .path = "/p/Link.endo", .target = "/p/real/Real.endo" },
                                 { .path = "/p/Text.endo", .target = "/p/real/Text.endo" } } },
            "/p/a.endo");
        CHECK(reported(program).empty());
        CHECK(orderOf(program) == "Text Real");
        CHECK(importsOf(program, program.graph.imports) == "Link=Real Real=Real Text=Text");
    }
    SECTION("a file next to a link does not replace the one next to the real file")
    {
        auto const program =
            load(LinkedFileSystem { { { .path = "/proj/deploy.endo", .content = "import Tools" },
                                      { .path = "/proj/Tools.endo", .content = "let right = 1" },
                                      { .path = "/bin/Tools.endo", .content = "let wrong = 1" } },
                                    { { .path = "/bin/deploy", .target = "/proj/deploy.endo" } } },
                 "/bin/deploy");
        CHECK(reported(program).empty());
        CHECK(orderOf(program) == "Tools");
        CHECK(program.graph.modules.at(0).source == "let right = 1");
    }
    SECTION("a linked module uses its real neighbour, whatever the order of the imports")
    {
        for (auto const* const source: { "import Link\nimport Text", "import Text\nimport Link" })
        {
            INFO(source);
            auto const program =
                load(LinkedFileSystem { { { .path = "/p/a.endo", .content = source },
                                          { .path = "/p/Text.endo", .content = "let near = 1" },
                                          { .path = "/p/Sub/Real.endo", .content = "import Text" },
                                          { .path = "/p/Sub/Text.endo", .content = "let real = 1" } },
                                        { { .path = "/p/Link.endo", .target = "/p/Sub/Real.endo" } } },
                     "/p/a.endo");
            CHECK(reported(program).empty());
            auto const& modules = program.graph.modules;
            REQUIRE(modules.size() == 3);
            CHECK(modules.at(program.graph.imports.at("Text")).source == "let near = 1");
            auto const& link = modules.at(program.graph.imports.at("Link"));
            CHECK(modules.at(link.imports.at("Text")).source == "let real = 1");
        }
    }
    SECTION("the neighbours of a linked module do not take a name")
    {
        // The two Text.endo are different files. Which one comes first makes no difference.
        for (auto const& [source, order]: std::to_array<std::pair<std::string_view, std::string_view>>(
                 { { "import Link\nimport Text", "C Text Link ./C ./Text" },
                   { "import Text\nimport Link", "C Text ./C ./Text Link" } }))
        {
            INFO(source);
            auto const program =
                load(LinkedFileSystem { { { .path = "/p/a.endo", .content = std::string { source } },
                                          { .path = "/lib/Text.endo", .content = "import C" },
                                          { .path = "/lib/C.endo", .content = "let c = 1" },
                                          { .path = "/real/Real.endo", .content = "import Text" },
                                          { .path = "/real/Text.endo", .content = "import C" },
                                          { .path = "/real/C.endo", .content = "let c = 2" } },
                                        { { .path = "/p/Link.endo", .target = "/real/Real.endo" } } },
                     "/p/a.endo");
            CHECK(reported(program).empty());
            CHECK(orderOf(program) == order);
        }
    }
}

TEST_CASE("ImportGraph: a long circle is shortened", "[frontend][modules]")
{
    auto const circleOf = [](int count) {
        auto files = InMemoryFileSystem { { .path = "/p/a.endo", .content = "import M1" } };
        for (auto const number: std::views::iota(1, count + 1))
            files.addFile(std::format("/p/M{}.endo", number),
                          std::format("import M{}", number < count ? number + 1 : 1));
        return reported(load(files, "/p/a.endo"));
    };
    CHECK(
        circleOf(11).contains(": circular import: M1 -> M2 -> M3 -> M4 -> M5 -> M6 -> M7 -> M8 -> M9 -> M10 "
                              "-> M11 -> M1; "));
    CHECK(
        circleOf(12).contains(": circular import: M1 -> M2 -> M3 -> M4 -> M5 -> M6 -> M7 -> M8 -> M9 -> M10 "
                              "-> \u2026 -> M12 -> M1; "));

    // Many circles, all through the first module.
    constexpr auto Count = 4'000;
    auto files = InMemoryFileSystem { { .path = "/p/a.endo", .content = "import M1" } };
    for (auto const number: std::views::iota(1, Count + 1))
        files.addFile(std::format("/p/M{}.endo", number),
                      std::format("import M1\nimport M{}", number < Count ? number + 1 : 1));
    auto const text = reported(load(files, "/p/a.endo"));
    CHECK(std::ranges::count(text, '\n') == Count + 1);
    CHECK(text.size() < std::size_t { Count } * 300);
}
