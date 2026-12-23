// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <format>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/check/ImportGraph.hpp>
#include <frontend/syntax/Parser.hpp>

using namespace endo::frontend;
using core::platform::testing::InMemoryFileSystem;

namespace
{

/// A file with what was loaded for it.
struct Program
{
    Diagnostics diagnostics;
    ImportGraph graph;
};

/// Loads what a file of a file system imports. Modules are also looked for in `/lib`.
[[nodiscard]] Program load(InMemoryFileSystem const& files, std::string const& path)
{
    auto program = Program { .diagnostics = Diagnostics { path }, .graph = {} };
    auto source = FileModuleSource { files, { "/lib" } };
    auto const file = syntax::parse(files.readFile(path).value(), path, program.diagnostics);
    program.graph = loadImports(file, path, source, program.diagnostics);
    return program;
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
