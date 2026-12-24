// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/Analysis.hpp>
#include <frontend/Utf8.hpp>
#include <frontend/check/ProcessorTime_testing.hpp>
#include <frontend/check/TestInference.hpp>
#include <frontend/syntax/TestCorpus.hpp>

using namespace endo::frontend;
using core::platform::testing::FileEntry;
using core::platform::testing::InMemoryFileSystem;

namespace
{

/// Counts how often a module is asked for in another source.
class CountingSource final: public ModuleSource
{
  public:
    explicit CountingSource(ModuleSource& source): _source { source } {}

    [[nodiscard]] std::expected<LoadedModule, ImportError> load(
        std::string_view moduleName, std::filesystem::path const& importer) override
    {
        ++loads;
        return _source.load(moduleName, importer);
    }

    [[nodiscard]] std::filesystem::path canonical(std::filesystem::path const& path) const override
    {
        return _source.canonical(path);
    }

    void forgetFiles() override { _source.forgetFiles(); }

    std::size_t loads = 0; ///< How often.

  private:
    ModuleSource& _source;
};

/// Analyses a source as the file `/p/t.endo`.
/// @param files The modules, in the folder `/p`.
[[nodiscard]] Analysis analysed(std::string_view source, std::vector<FileEntry> const& files = {})
{
    auto fs = InMemoryFileSystem {};
    for (auto const& file: files)
        std::ignore = fs.writeFile(file.path, file.content);
    auto modules = FileModuleSource { fs, {} };
    return Analyzer { Catalogue::builtIn(), modules }.analyze("/p/t.endo", std::string { source });
}

/// A source with one `^` at the place that a test is about, which is not a part of it.
struct Marked
{
    std::string source;
    SourcePosition position;
};

[[nodiscard]] Marked marked(std::string_view text)
{
    auto const at = text.find('^');
    auto const front = text.substr(0, at);
    auto const line = static_cast<uint32_t>(std::ranges::count(front, '\n')) + 1;
    auto const column = static_cast<uint32_t>(front.size() - (front.rfind('\n') + 1)) + 1;
    return { .source = std::string { front }.append(text.substr(at + 1)),
             .position = { .line = line, .column = column } };
}

[[nodiscard]] std::string shown(SourceRange const& range)
{
    return std::format("{}:{}-{}", range.line, range.column, range.endColumn);
}

[[nodiscard]] std::string_view shown(SymbolKind kind)
{
    // In the order of SymbolKind.
    constexpr auto Names = std::to_array<std::string_view>(
        { "local", "value", "function", "property", "type", "case", "field", "module", "condition" });
    return Names.at(static_cast<std::size_t>(kind));
}

/// @return `kind name: type @ definition; uses`, where the file of a definition is only shown if it is
/// another.
[[nodiscard]] std::string shown(Analysis const& analysis, Symbol const& symbol)
{
    auto text = std::format("{} {}", shown(symbol.kind), symbol.name);
    if (auto const type = analysis.typeOf(symbol))
        text += ": " + toString(*type);
    if (auto const& place = symbol.definition)
        text += std::format(" @ {}{}",
                            place->file == analysis.path() ? "" : place->file.generic_string() + ":",
                            shown(place->range));
    for (auto const& use: symbol.uses)
        text += (&use == &symbol.uses.front() ? "; " : ", ") + shown(use);
    return text;
}

/// @return What the name at the `^` stands for, see above.
[[nodiscard]] std::string symbolAt(std::string_view text, std::vector<FileEntry> const& files = {})
{
    auto const [source, position] = marked(text);
    auto const analysis = analysed(source, files);
    auto const* const name = analysis.nameAt(position);
    return name == nullptr ? "nothing" : shown(analysis, *name->symbol);
}

/// @return The type of the innermost expression or pattern at the `^`.
[[nodiscard]] std::string typeAt(std::string_view text)
{
    auto const [source, position] = marked(text);
    auto const analysis = analysed(source);
    auto const nodes = analysis.nodesAt(position);
    if (nodes.empty())
        return "nothing";
    auto const type = analysis.typeOf(std::visit([](auto const* node) { return node->id; }, nodes.back()));
    return type ? toString(*type) : "unknown";
}

/// @return The names of the symbols of this file that a plain name can mean at the `^`, sorted.
[[nodiscard]] std::string visibleAt(std::string_view text)
{
    auto const [source, position] = marked(text);
    auto const analysis = analysed(source);
    auto names = std::set<std::string> {};
    for (auto const& symbol: analysis.symbols())
        if (auto const range = symbol.visibleIn;
            range && SourcePosition { .line = range->line, .column = range->column } <= position
            && position <= SourcePosition { .line = range->endLine, .column = range->endColumn })
            names.insert(symbol.name);
    return names | std::views::join_with(' ') | std::ranges::to<std::string>();
}

/// @return The text that a range has in a source without CRLF.
[[nodiscard]] std::string textIn(std::string_view source, SourceRange const& range)
{
    auto text = std::string {};
    auto position = SourcePosition {};
    while (!source.empty())
    {
        auto const character = firstCharacterOf(source);
        if (position >= SourcePosition { .line = range.line, .column = range.column }
            && position < SourcePosition { .line = range.endLine, .column = range.endColumn })
            text += source.substr(0, character.length);
        source.remove_prefix(character.length);
        position = character.value == U'\n'
                       ? SourcePosition { .line = position.line + 1, .column = 1 }
                       : SourcePosition { .line = position.line, .column = position.column + 1 };
    }
    return text;
}

/// Asks everything at a place, so that a mistake in an answer shows as a crash or a wrong range.
/// @return What is wrong; empty if nothing is.
[[nodiscard]] std::string mistakesAt(Analysis const& analysis, SourcePosition position)
{
    auto const isAround = [&](SourceRange const& range) {
        return SourcePosition { .line = range.line, .column = range.column } <= position
               && position <= SourcePosition { .line = range.endLine, .column = range.endColumn };
    };
    for (auto const& node: analysis.nodesAt(position))
    {
        if (!std::visit([&](auto const* each) { return isAround(each->range); }, node))
            return "a node that is somewhere else";
        std::ignore = analysis.typeOf(std::visit([](auto const* each) { return each->id; }, node));
    }
    auto const* const name = analysis.nameAt(position);
    if (name == nullptr)
        return {};
    std::ignore = analysis.typeOf(*name->symbol);
    return isAround(name->range) ? std::string {} : "a name that is somewhere else";
}

constexpr auto Sample = std::string_view { R"(# A sample with most kinds of names.
import Tools
open Tools with (twice)

type Point = { x: i64; y: i64 }
type Shape =
    | Circle of radius: f64
    | Dot of Point

module Inner =
    let one = 1

let origin = { x = 0; y = 0 }
let add a b = a + b (* the sum *)
let rec count n = if n == 0 then 0 else count (n - 1)

let area shape =
    match shape with
    | Circle r -> r * r
    | Shape.Dot { x = 0; _ } -> 0.0
    | Dot { x; y = other } ->
        let sum = add x other
        f64 sum

let mut stored = 1
let size with get () = stored and set (v) = stored <- v
let safe text = try (parseI64 text)? with | e -> 0

let moved = { origin with x = twice Inner.one }
for i in [1; 2] do
    println $"{moved.x} {i} {[i].length}"
[for i in [1; 2] when i > 1 -> i |> add 1] |> println
& echo (count 3) a#b # done
)" };

[[nodiscard]] std::vector<FileEntry> sampleModules()
{
    return { { .path = "/p/Tools.endo", .content = "/// Doubles.\nlet twice n = n * 2\n" } };
}

} // namespace

TEST_CASE("Analysis: a mistake leaves the types of all other statements", "[frontend][analysis]")
{
    auto const source = std::string_view { "let inc x = x + 1\nlet wrong = inc \"a\"\nlet last = inc 2\n" };
    auto const analysis = analysed(source);
    CHECK(analysis.diagnostics().size() == 1);
    CHECK(analysis.diagnostics().front().range.line == 2);
    CHECK(typeAt("let inc x = ^x + 1\nlet wrong = inc \"a\"\nlet last = inc 2") == "i64");
    CHECK(typeAt("let inc x = x + 1\nlet wrong = inc \"a\"\nlet la^st = inc 2") == "i64");
    CHECK(typeAt("let inc x = x + 1\nlet y = = 3\nlet last = in^c 2") == "i64 -> i64");
}

TEST_CASE("Analysis: the type at a place", "[frontend][analysis]")
{
    CHECK(typeAt("let xs = [1; ^2]") == "i64");
    CHECK(typeAt("let xs =^ [1; 2]") == "unknown");
    CHECK(typeAt("let xs = ^[1; 2]") == "list<i64>");
    CHECK(typeAt("let xs = [1; 2]^") == "list<i64>");
    CHECK(typeAt("let same x = x\nlet y = sa^me \"a\"") == "str -> str");
    CHECK(typeAt("let a = 1\n^\nlet b = 2") == "nothing");
}

TEST_CASE("Analysis: a local, with its definition and uses", "[frontend][analysis]")
{
    CHECK(symbolAt("let f x =\n    let y = ^x + 1\n    y * x") == "local x: i64 @ 1:7-8; 2:13-14, 3:9-10");
    CHECK(symbolAt("let f x =\n    let y^ = x + 1\n    y * x") == "local y: i64 @ 2:9-10; 3:5-6");
    // The first local of each function has the same number.
    CHECK(symbolAt("let f x = x + 1\nlet g x = ^x * 2") == "local x: i64 @ 2:7-8; 2:11-12");
    CHECK(symbolAt("let f = fun x -> x + 1\nlet g = fun x -> ^x * 2") == "local x: i64 @ 2:13-14; 2:18-19");
    CHECK(symbolAt("let f x =\n    let x = x + 1\n    ^x") == "local x: i64 @ 2:9-10; 3:5-6");
    CHECK(symbolAt("let f v =\n    let g y = y\n    ^g v") == "local g: 'a -> 'a @ 2:9-10; 3:5-6");
}

TEST_CASE("Analysis: functions and values of the file", "[frontend][analysis]")
{
    CHECK(symbolAt("let same x = x\nlet a = sa^me 1\nlet b = same \"b\"")
          == "function same: 'a -> 'a @ 1:5-9; 2:9-13, 3:9-13");
    CHECK(symbolAt("let x = 1\nlet x = \"a\"\nprintln ^x") == "value x: str @ 2:5-6; 3:9-10");
    CHECK(symbolAt("let mut n = 1\n^n <- n + 1") == "value n: i64 @ 1:9-10; 2:1-2, 2:6-7");
    CHECK(symbolAt("module Inner =\n    let one = 1\nlet two = Inner.^one + 1")
          == "value one: i64 @ 2:9-12; 3:17-20");
    CHECK(symbolAt("module Inner =\n    let one = 1\nlet two = In^ner.one + 1")
          == "module Inner @ 1:8-13; 3:11-16");
    CHECK(symbolAt("let mut n = 1\nlet size with get () = n and set (v) = n <- v\nsi^ze <- size + 1")
          == "property size: i64 @ 2:5-9; 3:1-5, 3:9-13");
}

TEST_CASE("Analysis: types, cases and fields", "[frontend][analysis]")
{
    CHECK(symbolAt("type P = { x: i64 }\nlet f (p: ^P) = p.x") == "type P @ 1:6-7; 2:11-12");
    CHECK(symbolAt("type P = { x: i64 }\nlet f (p: P) = p.^x\nlet o = { x = 1 }")
          == "field x: P -> i64 @ 1:12-13; 2:18-19, 3:11-12");
    CHECK(symbolAt("type S =\n    | A of i64\n    | B\nlet a = S.^A 1")
          == "case A: i64 -> S @ 2:7-8; 4:11-12");
    CHECK(symbolAt("type S =\n    | A of i64\n    | B\nlet a = ^S.A 1") == "type S @ 1:6-7; 4:9-10");
    CHECK(symbolAt("type Port = i64 where self > 0\nlet p = ^Port 1\nlet q = tryPort 2")
          == "type Port @ 1:6-10; 2:9-13, 3:9-16");
}

TEST_CASE("Analysis: what is built in has a type but no definition", "[frontend][analysis]")
{
    CHECK(symbolAt("println ^(String.trim \"a\")").starts_with("nothing"));
    CHECK(symbolAt("let n = [1].len^gth") == "function length: list<'a> -> i64; 1:13-19");
    CHECK(symbolAt("let n = Option.^map (_ + 1) (Some 1)")
          == "function map: ('a -> 'b) -> option<'a> -> option<'b>; 1:16-19");
    CHECK(symbolAt("let n = Opt^ion.map (_ + 1) (Some 1)") == "module Option; 1:9-15");
}

TEST_CASE("Analysis: definitions in other files", "[frontend][analysis]")
{
    auto const files = std::vector<FileEntry> {
        { .path = "/p/Tools.endo",
          .content =
              "# Doubles.\nlet twice n = n * 2\ntype T = { size: i64 }\nmodule In =\n    let one = 1\n" }
    };
    CHECK(symbolAt("import Tools\nlet a = Tools.tw^ice 1", files)
          == "function twice: i64 -> i64 @ /p/Tools.endo:2:5-10; 2:15-20");
    CHECK(symbolAt("import Tools\nlet a = To^ols.twice 1", files)
          == "module Tools @ /p/Tools.endo:1:1-1; 1:8-13, 2:9-14");
    CHECK(symbolAt("import Tools\nopen Tools with (tw^ice)\nlet a = twice 1", files)
          == "function twice: i64 -> i64 @ /p/Tools.endo:2:5-10; 2:18-23, 3:9-14");
    CHECK(symbolAt("import Tools\nlet f (t: Tools.T) = t.^size", files)
          == "field size: Tools.T -> i64 @ /p/Tools.endo:3:12-16; 2:24-28");
    CHECK(symbolAt("import Tools\nlet a = Tools.In.^one", files)
          == "value one: i64 @ /p/Tools.endo:5:9-12; 2:18-21");
    // The comments of a module are there too, for the text above a definition.
    auto const analysis = analysed("import Tools\nlet a = Tools.twice 1", files);
    CHECK(analysis.modules().modules.front().file.comments.front().text == "# Doubles.");
}

TEST_CASE("Analysis: errors in an imported module are not those of the file", "[frontend][analysis]")
{
    auto const files = std::vector<FileEntry> { { .path = "/p/Tools.endo",
                                                  .content = "let bad = 1 + \"a\"\nlet good = 1\n" } };
    auto const analysis = analysed("import Tools\nprintln Tools.good\n", files);
    CHECK(analysis.diagnostics().empty());
    CHECK(analysis.modules().modules.front().diagnostics.hasErrors());
    CHECK(symbolAt("import Tools\nlet a = Tools.go^od\n", files)
          == "value good: i64 @ /p/Tools.endo:2:5-9; 2:15-19");
}

TEST_CASE("Analysis: two modules that import each other", "[frontend][analysis]")
{
    auto const files = std::vector<FileEntry> {
        { .path = "/p/Left.endo", .content = "import Right\nlet one = 1\nlet two = Right.two\n" },
        { .path = "/p/Right.endo", .content = "import Left\nlet two = 2\nlet one = Left.one\n" }
    };
    auto const analysis = analysed("import Left\nimport Right\nprintln Left.one\n", files);
    CHECK(analysis.diagnostics().empty());
    REQUIRE(analysis.modules().modules.size() == 2);
    CHECK(std::ranges::any_of(analysis.modules().modules,
                              [](ImportedModule const& module) { return module.diagnostics.hasErrors(); }));
    CHECK(symbolAt("import Left\nlet a = Left.on^e\n", files)
          == "value one: i64 @ /p/Left.endo:2:5-8; 2:14-17");
    // The file itself can be a part of the circle.
    CHECK(analysed("import Left\nlet two = 2\n",
                   { { .path = "/p/Left.endo", .content = "import Left\nlet one = 1\n" } })
              .modules()
              .modules.size()
          == 1);
}

TEST_CASE("Analysis: where names are visible", "[frontend][analysis]")
{
    CHECK(visibleAt("let a = 1\nlet f x =\n    let y = x\n    ^y\nlet b = 2") == "a x y");
    CHECK(visibleAt("let a = 1\nlet f x =\n    let y = ^x\n    y\nlet b = 2") == "a x");
    CHECK(visibleAt("let a = 1\nlet f x =\n    x\nlet b = ^2") == "a f");
    CHECK(visibleAt("let rec f x = ^x") == "f x");
    CHECK(visibleAt("let f v =\n    match v with\n    | Some n -> ^n\n    | None -> 0") == "n v");
    CHECK(visibleAt("let f v =\n    match v with\n    | Some n -> n\n    | None -> ^0") == "v");
    CHECK(visibleAt("let xs = [for i in [1] -> ^i]") == "i");
    CHECK(visibleAt("module M =\n    let one = 1\nlet x = ^2").empty());
}

TEST_CASE("Analysis: while something is being typed", "[frontend][analysis]")
{
    // The parameters are known behind the end of the source, also on the next line. The function is so too,
    // since such a place is also the one behind it.
    CHECK(visibleAt("let a = 1\nlet f x = ^") == "a f x");
    CHECK(visibleAt("let a = 1\nlet f x =\n    ^") == "a f x");
    CHECK(visibleAt("let a = 1\nlet f x =\n    let y = x\n    ^\n") == "a f x y");
    CHECK(visibleAt("let f x =\n    g ^\nlet a = 1\n") == "f x");
    // What stands in front of a dot has a type.
    CHECK(typeAt("type P = { x: i64 }\nlet p = { x = 1 }\nlet y = p^.") == "P");
    CHECK(typeAt("type P = { x: i64 }\nlet p = { x = 1 }\nprintln p^.\nlet z = 1") == "P");
    CHECK(typeAt("let xs = [1]\nlet ys = xs^ |>") == "list<i64>");
}

TEST_CASE("Analysis: a mistake in a function leaves the rest of it", "[frontend][analysis]")
{
    constexpr auto Front =
        std::string_view { "let f (x: i64) =\n    let a = x + 1\n    let b = a +\n    let c = a * 2\n" };
    CHECK(typeAt(std::string { Front } + "    c^\n") == "i64");
    CHECK(symbolAt(std::string { Front } + "    c^\n") == "local c: i64 @ 4:9-10; 5:5-6");
    CHECK(visibleAt(std::string { Front } + "    ^\n") == "a b c f x");
    auto const analysis = analysed(std::string { Front } + "    c + b + d\n");
    // Whether 'd' is a mistake of its own is not known.
    CHECK(testing::messages({ std::from_range, analysis.diagnostics() }).starts_with("3:"));
    CHECK(analysis.diagnostics().size() == 1);
}

TEST_CASE("Analysis: one mistake in a function is one error", "[frontend][analysis]")
{
    for (auto const* const line: { "xs |> length ) |> println", "n = 5", "xs )", "length xs = 2" })
    {
        auto const source = std::format(
            "let f (xs: list<i64>) =\n    let mut n = 1\n    n <- 2\n    {}\n    println n\n", line);
        CAPTURE(source);
        auto const analysis = analysed(source);
        CHECK(testing::messages({ std::from_range, analysis.diagnostics() }).starts_with("4:"));
        CHECK(analysis.diagnostics().size() == 1);
    }
}

TEST_CASE("Analysis: one mistake at the top level is one error", "[frontend][analysis]")
{
    for (auto const* const line: { "n = 5", "n )", "n = n + 1" })
    {
        auto const source = std::format("let mut n = 1\n{}\nprintln n\n", line);
        CAPTURE(source);
        auto const analysis = analysed(source);
        CHECK(testing::messages({ std::from_range, analysis.diagnostics() }).starts_with("2:"));
        CHECK(analysis.diagnostics().size() == 1);
    }
}

TEST_CASE("Analysis: each name covers exactly its text", "[frontend][analysis]")
{
    auto const check = [](std::string const& name, std::string const& source, Analysis const& analysis) {
        CAPTURE(name);
        for (auto const& each: analysis.names())
        {
            auto const text = textIn(source, each.range);
            CAPTURE(shown(each.range), text, each.symbol->name);
            // `tryPort` is a use of the type `Port`.
            if (text != each.symbol->name && text != "try" + each.symbol->name)
                FAIL_CHECK("another text");
        }
        CHECK(std::ranges::is_sorted(analysis.names(), {}, &NameAt::range));
    };
    check("sample", std::string { Sample }, analysed(Sample, sampleModules()));
    for (auto const& program: syntax::testing::corpus(ENDO_STRICT_TESTS_DIR))
        if (!program.source.contains('\r'))
            check(program.name, program.source, analysed(program.source));
}

TEST_CASE("Analysis: the sample has no mistake", "[frontend][analysis]")
{
    auto const all = analysed(Sample, sampleModules());
    CHECK_THAT(testing::messages({ std::from_range, all.diagnostics() }), Catch::Matchers::Equals(""));
    CHECK(all.tree().comments.size() == 3);
}

TEST_CASE("Analysis: every start of a source gives a result", "[frontend][analysis]")
{
    auto const files = sampleModules();
    auto position = SourcePosition {};
    for (auto const length: std::views::iota(std::size_t { 0 }, Sample.size() + 1))
    {
        auto const analysis = analysed(Sample.substr(0, length), files);
        auto const mistakes = mistakesAt(analysis, position);
        if (!mistakes.empty())
        {
            CAPTURE(Sample.substr(0, length));
            FAIL_CHECK(mistakes);
        }
        if (length < Sample.size())
            position = Sample[length] == '\n'
                           ? SourcePosition { .line = position.line + 1, .column = 1 }
                           : SourcePosition { .line = position.line, .column = position.column + 1 };
    }
}

TEST_CASE("Analysis: a source with a missing part gives a result everywhere", "[frontend][analysis]")
{
    auto const files = sampleModules();
    constexpr auto Missing = std::size_t { 7 };
    for (auto const start: std::views::iota(std::size_t { 0 }, Sample.size() / Missing))
    {
        auto source = std::string { Sample };
        source.erase(start * Missing, Missing);
        auto const analysis = analysed(source, files);
        auto position = SourcePosition {};
        for (auto const character: source)
        {
            if (auto const mistakes = mistakesAt(analysis, position); !mistakes.empty())
            {
                CAPTURE(source, position.line, position.column);
                FAIL_CHECK(mistakes);
            }
            position = character == '\n'
                           ? SourcePosition { .line = position.line + 1, .column = 1 }
                           : SourcePosition { .line = position.line, .column = position.column + 1 };
        }
    }
}

TEST_CASE("Analysis: the programs with a missing part give a result", "[.][frontend][analysis][slow]")
{
    // Random, but the same in each run.
    auto step = std::size_t { 0 };
    for (auto const& program: syntax::testing::corpus(ENDO_STRICT_TESTS_DIR))
        for (auto start = std::size_t { 0 };
             auto const count: std::views::iota(std::size_t { 0 }, std::size_t { 60 }))
        {
            start = (start + 7919 + step++) % (program.source.size() + 1);
            auto source = program.source;
            source.erase(start, count % 2 == 0 ? std::string::npos : 1 + (count % 23));
            UNSCOPED_INFO(program.name << " " << start << " " << count);
            auto const analysis = analysed(source);
            CHECK(analysis.tree().comments.size() <= source.size());
            for (auto const& name: analysis.names())
                CHECK(mistakesAt(analysis, { .line = name.range.line, .column = name.range.column }).empty());
        }
}

TEST_CASE("Analysis: a source without statements, and one whose imports are missing", "[frontend][analysis]")
{
    CHECK(analysed("").diagnostics().empty());
    CHECK(analysed("").nodesAt({}).empty());
    CHECK(analysed("").nameAt({}) == nullptr);
    auto const comments = analysed("# one\n(* two *)");
    CHECK(comments.diagnostics().empty());
    CHECK(comments.tree().comments.size() == 2);
    CHECK(comments.names().empty());

    auto const missing = analysed("import Nowhere\nlet a = Nowhere.f 1\nlet b = 2");
    REQUIRE_FALSE(missing.diagnostics().empty());
    CHECK(missing.diagnostics().front().message.contains("no module 'Nowhere'"));
    CHECK(missing.modules().modules.empty());
    CHECK(symbolAt("import Nowhere\nlet a = Nowhere.f 1\nlet ^b = 2") == "value b: i64 @ 3:5-6");
    CHECK(symbolAt("import No^where") == "nothing");
}

TEST_CASE("Analyzer: a module is read and checked once until files change", "[frontend][analysis]")
{
    auto fs = InMemoryFileSystem {};
    auto const write = [&](std::string_view path, std::string_view content) {
        REQUIRE(fs.writeFile(path, content));
    };
    write("/p/Base.endo", "let one = 1\n");
    write("/p/Tools.endo", "import Base\nlet two = Base.one + 1\nlet bad = 1 + \"a\"\n");
    auto files = FileModuleSource { fs, { "/lib" } };
    auto modules = CountingSource { files };
    auto analyzer = Analyzer { Catalogue::builtIn(), modules };
    auto const typeOfA = [&] {
        auto const analysis = analyzer.analyze("/p/t.endo", "import Tools\nlet a = Tools.two\n");
        // The errors of a module are there each time.
        CHECK(analysis.modules().modules.back().diagnostics.all().size() == 1);
        auto const type = analysis.typeOf(*analysis.nameAt({ .line = 2, .column = 5 })->symbol);
        return type ? toString(*type) : "unknown";
    };
    CHECK(typeOfA() == "i64");
    CHECK(modules.loads == 2);
    CHECK(analyzer.checkedModules() == 2);

    // Nothing is read, also if it has changed and nobody has said so.
    write("/p/Base.endo", "let one = 1.5\n");
    write("/p/Tools.endo", "import Base\nlet two = Base.one + 1.0\nlet bad = 1 + \"a\"\n");
    CHECK(typeOfA() == "i64");
    CHECK(modules.loads == 2);
    CHECK(analyzer.checkedModules() == 2);

    analyzer.filesChanged();
    CHECK(typeOfA() == "f64");
    CHECK(modules.loads == 4);
    CHECK(analyzer.checkedModules() == 4);

    // What is read again but the same is not checked again.
    analyzer.filesChanged();
    CHECK(typeOfA() == "f64");
    CHECK(modules.loads == 6);
    CHECK(analyzer.checkedModules() == 4);
}

TEST_CASE("Analyzer: only some files change", "[frontend][analysis]")
{
    auto fs = InMemoryFileSystem {};
    auto const write = [&](std::string_view path, std::string_view content) {
        REQUIRE(fs.writeFile(path, content));
    };
    write("/p/Base.endo", "let one = 1\n");
    write("/lib/Tools.endo", "let two = 2\n");
    auto files = FileModuleSource { fs, { "/lib" } };
    auto modules = CountingSource { files };
    auto analyzer = Analyzer { Catalogue::builtIn(), modules };
    auto const analyse = [&](std::string_view source) {
        auto const analysis = analyzer.analyze("/p/t.endo", std::string { source });
        return testing::messages({ std::from_range, analysis.diagnostics() });
    };
    constexpr auto Source =
        std::string_view { "uses console\nimport Base\nimport Tools\nprintln (Base.one + Tools.two)\n" };
    auto const changed = [&](std::filesystem::path const& path) {
        analyzer.filesChanged(std::array { path });
    };
    CHECK(analyse(Source).empty());
    CHECK(modules.loads == 2);

    // A module that is known: only this one is read again.
    write("/p/Base.endo", "let one = \"a\"\n");
    changed("/p/../p/Base.endo");
    CHECK_FALSE(analyse(Source).empty());
    CHECK(modules.loads == 3);
    CHECK(analyzer.checkedModules() == 3);
    write("/p/Base.endo", "let one = 1\n");
    changed("/p/Base.endo");
    CHECK(analyse(Source).empty());

    // The text only: a file that is not kept makes nothing be read again.
    auto const loads = modules.loads;
    analyzer.textChanged("/p/t.endo");
    CHECK(analyse(Source).empty());
    CHECK(modules.loads == loads);
    analyzer.textChanged("/p/Base.endo");
    CHECK(analyse(Source).empty());
    CHECK(modules.loads == loads + 1);

    // A new file can hide one that was found before.
    write("/p/Tools.endo", "let other = 2\n");
    changed("/p/Tools.endo");
    CHECK_FALSE(analyse(Source).empty());

    // A module that was missing is found once it is there.
    CHECK_FALSE(analyse("import New").empty());
    write("/p/New.endo", "let x = 1\n");
    CHECK_FALSE(analyse("import New").empty());
    changed("/p/New.endo");
    CHECK(analyse("uses console\nimport New\nprintln New.x").empty());

    // One that is gone is missing.
    REQUIRE(fs.remove("/p/New.endo"));
    changed("/p/New.endo");
    CHECK_FALSE(analyse("uses console\nimport New\nprintln New.x").empty());
}

TEST_CASE("Analysis: a prompt has no path", "[frontend][analysis]")
{
    auto fs = InMemoryFileSystem {};
    auto modules = FileModuleSource { fs, {} };
    auto const analysis = Analyzer { Catalogue::builtIn(), modules }.analyze({}, "let _x = 1");
    CHECK(analysis.diagnostics().empty());
    CHECK(analysis.symbols().size() == 1);
}

TEST_CASE("Analysis: time of the largest file", "[.][frontend][analysis][time]")
{
    auto programs = syntax::testing::corpus(ENDO_STRICT_TESTS_DIR);
    programs.append_range(syntax::testing::corpus(ENDO_EXAMPLES_DIR));
    auto const largest = std::ranges::max(programs, {}, [](auto const& each) { return each.source.size(); });
    std::ignore = Catalogue::builtIn();
    auto const seconds = testing::timeOf([&] { std::ignore = analysed(largest.source); });
    WARN(std::format("{}, {} bytes: {:.1f} ms", largest.name, largest.source.size(), seconds * 1000));
    CHECK(seconds < 1.0);
}
