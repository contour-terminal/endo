// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>

#include <frontend/check/Exhaustiveness.hpp>
#include <frontend/check/ProcessorTime_testing.hpp>
#include <frontend/check/TestInference.hpp>
#include <frontend/syntax/Table.hpp>
#include <frontend/syntax/TestCorpus.hpp>
#include <frontend/syntax/TestParser.hpp>
#include <frontend/syntax/TestPrograms.hpp>

using namespace endo::frontend;
using namespace endo::frontend::testing;
using Catch::Generators::from_range;

namespace
{

/// @return What is reported for the patterns of a source; the messages of inference, if there are any.
/// @param imported The modules that it imports.
[[nodiscard]] std::string coverageIn(std::string_view source, ModuleExports const& imported = {})
{
    auto const result = inferredWith(source, imported);
    if (!result.diagnostics.empty())
        return "not typed: " + messages(result.diagnostics);
    auto diagnostics = Diagnostics { "t.endo" };
    checkExhaustiveness(result.file, Catalogue::builtIn(), imported, diagnostics);
    auto const all = diagnostics.all();
    return messages({ all.begin(), all.end() });
}

/// Declarations that the samples use.
constexpr auto Types = std::string_view {
    "type Shape =\n    | Circle of radius: f64\n    | Rect of width: f64 * height: f64\n    | Point\n"
    "type Tree<'a> =\n    | Leaf\n    | Node of 'a * Tree<'a> * Tree<'a>\n"
    "type Color = | Red | Green | Blue\n"
    "type Pos = { x: i64; isSet: bool }\n"
    "module Inner =\n    type Side = | Left | Right\n"
};

/// The arms of a `match` on a parameter, and what is missing. Everything is written on one line, with `|` in
/// front of each arm.
struct Sample
{
    std::string_view type;    ///< The type of the parameter.
    std::string_view arms;    ///< Each with a body.
    std::string_view missing; ///< The missing pattern; empty if there is none.
};

constexpr auto Samples = std::to_array<Sample>({
    // option and result
    { .type = "option<i64>", .arms = "| Some x -> 1", .missing = "None" },
    { .type = "option<i64>", .arms = "| None -> 1", .missing = "Some _" },
    { .type = "option<i64>", .arms = "| Some x -> 1 | None -> 2", .missing = "" },
    { .type = "option<i64>", .arms = "| Some 1 -> 1 | None -> 2", .missing = "Some _" },
    { .type = "option<option<i64>>", .arms = "| Some (Some _) -> 1 | None -> 2", .missing = "Some None" },
    { .type = "option<option<i64>>", .arms = "| Some None -> 1 | None -> 2", .missing = "Some (Some _)" },
    { .type = "result<i64, str>", .arms = "| Ok x -> 1 | Error \"a\" -> 2", .missing = "Error _" },
    { .type = "result<i64, str>", .arms = "| Ok x -> 1 | Error e -> 2", .missing = "" },
    // Lists
    { .type = "list<i64>", .arms = "| [] -> 1 | [x] -> 2", .missing = "_ :: _ :: _" },
    { .type = "list<i64>", .arms = "| [x] -> 2", .missing = "[]" },
    { .type = "list<i64>", .arms = "| [] -> 1 | x :: rest -> 2", .missing = "" },
    { .type = "list<i64>", .arms = "| [] -> 1 | [x] -> 2 | [x; y] -> 3 | a :: b :: c -> 4", .missing = "" },
    { .type = "list<bool>",
      .arms = "| [] -> 1 | true :: _ -> 2 | [false] -> 3 | [_; _] -> 4",
      .missing = "false :: _ :: _ :: _" },
    { .type = "list<option<i64>>", .arms = "| [] -> 1 | Some _ :: _ -> 2", .missing = "None :: _" },
    { .type = "list<list<i64>>", .arms = "| [] -> 1 | [] :: _ -> 2", .missing = "(_ :: _) :: _" },
    // Tuples
    { .type = "(bool, bool)", .arms = "| (true, _) -> 1 | (_, true) -> 2", .missing = "(false, false)" },
    { .type = "(bool, bool)", .arms = "| (true, _) -> 1 | (_, true) -> 2 | (false, _) -> 3", .missing = "" },
    { .type = "(i64, bool)", .arms = "| (0, true) -> 1 | (_, true) -> 2", .missing = "(0, false)" },
    { .type = "(str, i64)", .arms = R"(| ("a\n", 1) -> 1 | (_, 2) -> 2)", .missing = R"(("a\n", _))" },
    { .type = "(i64, i64)", .arms = "| (0, _) -> 1", .missing = "any other value" },
    { .type = "(Color, Color)",
      .arms = "| (Red, _) -> 1 | (_, Red) -> 2 | (Green, Green) -> 3 | (Blue, _) -> 4",
      .missing = "(Green, Blue)" },
    // Records
    { .type = "Pos",
      .arms = "| { x = 0; _ } -> 1 | { isSet = true; _ } -> 2",
      .missing = "{ isSet = false; _ }" },
    { .type = "Pos", .arms = "| { isSet = true; _ } -> 2", .missing = "{ isSet = false; _ }" },
    { .type = "Pos", .arms = "| { x = 1; isSet = _ } -> 1", .missing = "any other value" },
    { .type = "Pos", .arms = "| { isSet = true; x } -> 1 | { x; isSet = false } -> 2", .missing = "" },
    { .type = "Pos", .arms = "| { x; isSet } -> 1", .missing = "" },
    // bool and other literals
    { .type = "bool", .arms = "| true -> 1", .missing = "false" },
    { .type = "bool", .arms = "| false -> 1", .missing = "true" },
    { .type = "bool", .arms = "| true -> 1 | false -> 2", .missing = "" },
    { .type = "i64", .arms = "| 0 -> 1 | 1 -> 2", .missing = "any other value" },
    { .type = "i64", .arms = "| 0 -> 1 | n -> 2", .missing = "" },
    { .type = "str", .arms = "| \"a\" -> 1", .missing = "any other value" },
    { .type = "f64", .arms = "| 0.5 -> 1", .missing = "any other value" },
    { .type = "unit", .arms = "| () -> 1", .missing = "" },
    // Unions
    { .type = "Shape",
      .arms = "| Circle r when r > 0.0 -> 1 | Rect _ -> 2 | Point -> 3",
      .missing = "Circle _" },
    { .type = "Shape", .arms = "| Circle r when r > 0.0 -> 1 | Point -> 2", .missing = "Circle _" },
    { .type = "Shape", .arms = "| Circle _ -> 1 | Point -> 2", .missing = "Rect _" },
    { .type = "Shape", .arms = "| Circle _ -> 1 | Rect (w, 1.0) -> 2 | Point -> 3", .missing = "Rect _" },
    { .type = "Shape", .arms = "| Circle _ | Rect _ -> 1 | Point -> 2", .missing = "" },
    { .type = "Inner.Side", .arms = "| Inner.Left -> 1", .missing = "Inner.Right" },
    { .type = "Tree<bool>",
      .arms = "| Leaf -> 1 | Node (true, _, _) -> 2 | Node (_, Leaf, _) -> 3 | Node (_, _, Leaf) -> 4",
      .missing = "Node (false, Node _, Node _)" },
    // or, as and when
    { .type = "Color", .arms = "| Red | Green -> 1", .missing = "Blue" },
    { .type = "Color", .arms = "| Red | Green | Blue -> 1", .missing = "" },
    { .type = "option<bool>", .arms = "| Some (true | false) -> 1 | None -> 2", .missing = "" },
    { .type = "(Color, bool)",
      .arms = "| ((Red | Blue), true) -> 1 | (_, false) -> 2",
      .missing = "(Green, true)" },
    { .type = "option<bool>", .arms = "| (Some true) as x -> 1 | None as y -> 2", .missing = "Some false" },
    { .type = "i64", .arms = "| n when n > 0 -> 1 | n when n <= 0 -> 2", .missing = "any other value" },
    { .type = "'a", .arms = "| x -> 1", .missing = "" },
    { .type = "'a", .arms = "| x when true -> 1", .missing = "any other value" },
});

/// Arms, and the places of the warnings as `column`, where the first arm starts in column 1.
struct UnreachableSample
{
    std::string_view type;    ///< The type of the parameter.
    std::string_view arms;    ///< Each with a body.
    std::string_view columns; ///< The columns with `, ` in between.
};

constexpr auto UnreachableSamples = std::to_array<UnreachableSample>({
    { .type = "bool", .arms = "| true -> 1 | false -> 2 | _ -> 3", .columns = "28" },
    { .type = "bool", .arms = "| true -> 1 | _ -> 2 | false -> 3", .columns = "24" },
    { .type = "i64", .arms = "| 1 -> 1 | 0x1 -> 2 | _ -> 3", .columns = "12" },
    { .type = "i64", .arms = "| 0 -> 1 | -0 -> 2 | _ -> 3", .columns = "12" },
    { .type = "i64", .arms = "| 1 -> 1 | -1 -> 2 | _ -> 3", .columns = "" },
    { .type = "bigint",
      .arms = "| 99999999999999999999 -> 1 | 099999999999999999999 -> 2 | _ -> 3",
      .columns = "31" },
    { .type = "f64", .arms = "| 1.0 -> 1 | 1.00 -> 2 | 1e0 -> 3 | _ -> 4", .columns = "14, 26" },
    { .type = "f32", .arms = "| 0.1 -> 1 | 0.1000000001 -> 2 | _ -> 4", .columns = "14" },
    { .type = "f64", .arms = "| 0.1 -> 1 | 0.1000000001 -> 2 | _ -> 4", .columns = "" },
    { .type = "str", .arms = R"(| "a" -> 1 | 'a' -> 2 | "b" -> 3 | _ -> 4)", .columns = "14" },
    { .type = "Size", .arms = "| 1KB -> 1 | 1024B -> 2 | 2KB -> 3 | _ -> 4", .columns = "14" },
    // A guard can refuse a value.
    { .type = "i64", .arms = "| n when n > 0 -> 1 | n -> 2", .columns = "" },
    { .type = "i64", .arms = "| n -> 2 | n when n > 0 -> 1", .columns = "12" },
    // Only all arms together cover the last one.
    { .type = "(bool, bool)",
      .arms = "| (true, _) -> 1 | (_, true) -> 2 | (false, false) -> 3 | (_, _) -> 4",
      .columns = "59" },
    { .type = "list<i64>", .arms = "| [] -> 1 | _ :: _ -> 2 | [x; y] -> 3", .columns = "27" },
    { .type = "Color", .arms = "| Red | Green -> 1 | Green -> 2 | Blue -> 3", .columns = "22" },
    // Alternatives
    { .type = "Color", .arms = "| Red -> 1 | Red | Green -> 2 | Blue -> 3", .columns = "14" },
    { .type = "option<i64>", .arms = "| Some (1 | 2 | 1) -> 1 | _ -> 2", .columns = "17" },
    { .type = "(bool, bool)",
      .arms = "| ((true | true), (false | false)) -> 1 | _ -> 2",
      .columns = "12, 28" },
    { .type = "i64", .arms = "| _ | 1 -> 1", .columns = "7" },
    { .type = "i64", .arms = "| _ -> 1 | 1 | 2 -> 2", .columns = "12" },
});

/// @param arms Arms, each with `|` in front.
/// @return A function with a `match` of them, whose first arm starts in column 1 of the last line.
[[nodiscard]] std::string matchOn(std::string_view type, std::string_view arms)
{
    return std::format("{}let f (s: {}) =\n    match s with\n    {}\n", Types, type, arms);
}

/// A program of the corpus.
struct WrongProgram
{
    std::string_view name;
    std::string_view message; ///< A part of what is reported for it.
};

/// Where the arms of matchOn() start.
constexpr auto ArmColumn = std::size_t { 5 };

} // namespace

TEST_CASE("Exhaustiveness: the missing pattern")
{
    auto const& sample = GENERATE(from_range(Samples));
    CAPTURE(sample.type, sample.arms);
    auto const found = coverageIn(matchOn(sample.type, sample.arms));
    if (sample.missing.empty())
    {
        CHECK(found.empty());
        return;
    }
    CHECK(found.contains(std::format("missing: {} -> ", sample.missing)));
    CHECK(std::ranges::count(found, '\n') == 1);

    // With an arm for it, or for `_`, nothing or something else is missing.
    auto const pattern = sample.missing == "any other value" ? std::string_view { "_" } : sample.missing;
    CHECK(found.contains(std::format("| {} -> …", pattern)));
    auto const more = coverageIn(matchOn(sample.type, std::format("{} | {} -> 9", sample.arms, pattern)));
    CAPTURE(more);
    CHECK(
        (more.empty()
         || (more.contains("missing: ") && !more.contains(std::format("missing: {} -> ", sample.missing)))));
}

TEST_CASE("Exhaustiveness: arms that are never reached")
{
    auto const& sample = GENERATE(from_range(UnreachableSamples));
    CAPTURE(sample.type, sample.arms);
    auto const result = inferred(matchOn(sample.type, sample.arms));
    REQUIRE(messages(result.diagnostics).empty());
    auto diagnostics = Diagnostics { "t.endo" };
    checkExhaustiveness(result.file, Catalogue::builtIn(), {}, diagnostics);
    auto columns = std::string {};
    for (auto const& each: diagnostics.all())
    {
        CHECK(each.severity == Severity::Warning);
        CHECK(each.message.contains("never reached"));
        columns += std::format("{}{}", columns.empty() ? "" : ", ", each.range.column - ArmColumn + 1);
    }
    CHECK(columns == sample.columns);
}

TEST_CASE("Exhaustiveness: the same answers as trying all values")
{
    /// A pattern for an option<bool>, with a bit for each of the values None, Some true and Some false.
    struct Part
    {
        std::string_view text;
        unsigned fits;
    };

    constexpr auto Parts = std::to_array<Part>({
        { .text = "_", .fits = 0b111 },
        { .text = "None", .fits = 0b001 },
        { .text = "Some _", .fits = 0b110 },
        { .text = "Some true", .fits = 0b010 },
        { .text = "Some (true | false)", .fits = 0b110 },
        { .text = "(None | Some false)", .fits = 0b101 },
        { .text = "(Some true | None)", .fits = 0b011 },
    });
    constexpr auto Values = 3U;
    constexpr auto Columns = 3U;
    constexpr auto AllValues = Values * Values * Values;
    constexpr auto Rounds = 400;
    constexpr auto MostArms = 9U;

    auto random = syntax::testing::Random { .state = 1 };
    for (auto const round: std::views::iota(0, Rounds))
    {
        auto source =
            std::string { "let f (s: (option<bool>, option<bool>, option<bool>)) =\n    match s with\n" };
        auto taken = std::array<bool, AllValues> {};
        auto unreached = std::string {};
        for (auto const arm: std::views::iota(uint64_t { 0 }, 1 + (random.next() % MostArms)))
        {
            auto row = std::array<Part, Columns> {};
            for (auto& part: row)
                part = std::span { Parts }[random.next() % Parts.size()];
            auto const isGuarded = random.next() % 4 == 0;
            source += std::format("    | ({}, {}, {}){} -> 1\n",
                                  row[0].text,
                                  row[1].text,
                                  row[2].text,
                                  isGuarded ? " when 1 > 0" : "");
            auto isReached = false;
            for (auto const value: std::views::iota(0U, AllValues))
            {
                auto const fits = (row[0].fits >> (value % Values))
                                  & (row[1].fits >> (value / Values % Values))
                                  & (row[2].fits >> (value / Values / Values)) & 1U;
                if (fits == 0 || taken.at(value))
                    continue;
                isReached = true;
                taken.at(value) = !isGuarded;
            }
            if (!isReached)
                unreached += std::format("{} ", arm + 3);
        }
        CAPTURE(round, source);
        auto const result = inferred(source);
        REQUIRE(messages(result.diagnostics).empty());
        auto diagnostics = Diagnostics { "t.endo" };
        checkExhaustiveness(result.file, Catalogue::builtIn(), {}, diagnostics);
        auto found = std::string {};
        constexpr auto ArmStart = 7U;
        for (auto const& each: diagnostics.all())
            if (each.severity == Severity::Warning && each.range.column == ArmStart)
                found += std::format("{} ", each.range.line);
        CHECK(found == unreached);
        CHECK(diagnostics.hasErrors() == !std::ranges::all_of(taken, std::identity {}));
    }
}

TEST_CASE("Exhaustiveness: unions of other modules")
{
    auto const all = exportsOf({
        { .name = "Hidden", .source = "type State =\n    | On of i64\n    | Off\n" },
        { .name = "Middle",
          .source = "import Hidden\nlet state (x: i64): Hidden.State = Hidden.On x\n"
                    "type Job =\n    | Waiting of Hidden.State\n    | Done\n" },
        { .name = "Geo",
          .source = "let private secret = 1\n"
                    "type Shape =\n    | Circle of f64\n    | Rect of f64 * f64\n    | Dot\n"
                    "type Tree<'a> =\n    | Leaf\n    | Node of 'a * Tree<'a>\n"
                    "module Inner =\n    type Side =\n        | Left\n        | Right\n" },
        { .name = "Other", .source = "type Shape =\n    | Square of f64\n    | Dot of i64\n    | Circle\n" },
    });

    /// The type of a parameter, the arms of a `match` on it, and what is missing.
    struct ModuleSample
    {
        std::string_view imports;
        std::string_view type;
        std::string_view arms;
        std::string_view missing; ///< Empty if there is nothing.
    };

    auto const sample = GENERATE(values<ModuleSample>({
        { "import Geo", "Geo.Shape", "| Geo.Circle _ -> 1 | Geo.Rect _ -> 2", "Geo.Dot" },
        { "import Geo", "Geo.Shape", "| Geo.Circle _ -> 1 | Geo.Dot -> 2", "Geo.Rect _" },
        { "import Geo",
          "Geo.Shape",
          "| Geo.Circle _ -> 1 | Geo.Rect (1.0, _) -> 2 | Geo.Dot -> 3",
          "Geo.Rect _" },
        { "import Geo", "Geo.Shape", "| Geo.Circle _ | Geo.Rect _ -> 1 | Geo.Dot -> 3", "" },
        { "import Geo", "Geo.Shape", "| Geo.Shape.Circle _ -> 1 | Geo.Shape.Rect _ -> 2", "Geo.Shape.Dot" },
        { "import Geo", "Geo.Inner.Side", "| Geo.Inner.Left -> 1", "Geo.Inner.Right" },
        // Which names are open is not known, but the one with the module always means the case.
        { "import Geo\nopen Geo", "Shape", "| Circle _ -> 1 | Rect _ -> 2", "Geo.Dot" },
        { "import Geo\nopen Geo with (Circle, Rect)",
          "Geo.Shape",
          "| Circle _ -> 1 | Rect _ -> 2",
          "Geo.Dot" },
        { "import Geo\nopen Geo", "Shape", "| Circle _ -> 1 | Rect _ -> 2 | Dot -> 3", "" },
        // Generic ones
        { "import Geo",
          "Geo.Tree<bool>",
          "| Geo.Leaf -> 1 | Geo.Node (true, _) -> 2",
          "Geo.Node (false, _)" },
        { "import Geo",
          "Geo.Tree<Geo.Shape>",
          "| Geo.Leaf -> 1 | Geo.Node (Geo.Dot, _) -> 2 | Geo.Node (_, Geo.Leaf) -> 3",
          "Geo.Node (Geo.Circle _, Geo.Node _)" },
        // The same names in two modules
        { "import Geo\nimport Other",
          "Other.Shape",
          "| Other.Square _ -> 1 | Other.Dot _ -> 2",
          "Other.Circle" },
        { "import Geo\nimport Other",
          "(Geo.Shape, Other.Shape)",
          "| (Geo.Dot, Other.Dot 1) -> 1 | (Geo.Circle _, _) -> 2 | (Geo.Rect _, _) -> 3 | (_, Other.Square "
          "_) -> 4"
          " | (_, Other.Circle) -> 5",
          "(Geo.Dot, Other.Dot _)" },
        { "import Other\ntype Shape =\n    | Circle\n    | Dot",
          "(Shape, Other.Shape)",
          "| (Circle, _) -> 1 | (Dot, Other.Circle) -> 2 | (Dot, Other.Square _) -> 3",
          "(Dot, Other.Dot _)" },
        // A module that is only reached through another one
        { "import Middle", "Middle.Job", "| Middle.Done -> 1", "Middle.Waiting _" },
        { "import Middle", "Middle.Job", "| Middle.Waiting s -> 1 | Middle.Done -> 2", "" },
        { "import Middle\nimport Hidden",
          "Middle.Job",
          "| Middle.Waiting (Hidden.On _) -> 1 | Middle.Done -> 2",
          "Middle.Waiting Hidden.Off" },
    }));
    auto imported = all;
    std::erase_if(imported, [&](auto const& each) {
        return !std::format("{}\n", sample.imports).contains(std::format("import {}\n", each.first));
    });
    auto const source = [&](std::string_view more) {
        return std::format("{}\nlet f (s: {}) =\n    match s with\n    {}{}\n",
                           sample.imports,
                           sample.type,
                           sample.arms,
                           more);
    };
    CAPTURE(source(""));
    auto const found = coverageIn(source(""), imported);
    CAPTURE(found);
    if (sample.missing.empty())
    {
        CHECK(found.empty());
        return;
    }
    CHECK(found.contains(std::format("missing: {} -> ", sample.missing)));
    CHECK(std::ranges::count(found, '\n') == 1);
    // What is missing can be written like that.
    auto const more = coverageIn(source(std::format(" | {} -> 9", sample.missing)), imported);
    CAPTURE(more);
    CHECK(!more.contains("not typed"));
    CHECK(!more.contains(std::format("missing: {} -> ", sample.missing)));
}

TEST_CASE("Exhaustiveness: a missing case that several types have")
{
    auto const imported = exportsOf({
        { .name = "Geo", .source = "type S =\n    | X\n    | Y\ntype T =\n    | Y\n    | Z\n" },
    });

    /// A file with a `match` that lacks an arm, and what is missing.
    struct Shared
    {
        std::string_view source;
        std::string_view missing;
    };

    auto const sample = GENERATE(values<Shared>({
        { "type U = | A | C\ntype V = | B | C\nlet f (u: U) =\n    match u with\n    | A -> 1", "U.C" },
        { "type U = | A | C\ntype V = | B | C\nlet f (u: U) =\n    match u with\n    | U.A -> 1", "U.C" },
        { "type U = | A | None\nlet f (o: option<i64>) =\n    match o with\n    | Some _ -> 1", "None" },
        { "type U = | A | None\nlet f (u: U) =\n    match u with\n    | A -> 1", "None" },
        { "import Geo\nlet f (s: Geo.S) =\n    match s with\n    | Geo.X -> 1", "Geo.S.Y" },
        { "module M =\n    type S = | X | Y\n    type T = | Y | Z\nlet f (s: M.S) =\n    match s with\n"
          "    | M.X -> 1",
          "M.S.Y" },
    }));
    CAPTURE(sample.source);
    auto const found = coverageIn(sample.source, imported);
    CAPTURE(found);
    CHECK(found.contains(std::format("missing: {} -> ", sample.missing)));
    // Nothing can name the `None` of an option if a type of the program has one.
    auto const isHidden = sample.source.contains("option<");
    CHECK(found.contains("| _ -> …") == isHidden);
    auto const arm = isHidden ? std::string_view { "_" } : sample.missing;
    auto const more = coverageIn(std::format("{}\n    | {} -> 9", sample.source, arm), imported);
    CHECK(more.empty());
}

TEST_CASE("Exhaustiveness: a union of a module that is not imported")
{
    // Its cases have no name here, but a name or `_` takes them all.
    auto imported = exportsOf({
        { .name = "Hidden", .source = "type State =\n    | On of i64\n    | Off\n" },
        { .name = "Middle",
          .source = "import Hidden\nlet state (x: i64): Hidden.State = Hidden.On x\n"
                    "let find (x: i64): option<Hidden.State> = Some (Hidden.On x)\n" },
    });
    imported.erase("Hidden");
    CHECK(coverageIn("import Middle\nlet f x =\n    match Middle.state x with\n    | s -> 1\n", imported)
              .empty());
    CHECK(coverageIn("import Middle\nlet f x =\n    match Middle.find x with\n    | Some _ -> 1\n", imported)
              .contains("missing: None"));
}

TEST_CASE("Exhaustiveness: a union of another module with an error")
{
    // The module has the error, so nothing is reported here.
    auto const imported =
        exportsOf({ { .name = "Broken", .source = "type T =\n    | A of Missing\n    | B\n" } });
    auto const result = inferredWith(
        "import Broken\nlet f (t: Broken.T) =\n    match t with\n    | Broken.B -> 1\n", imported);
    auto diagnostics = Diagnostics { "t.endo" };
    checkExhaustiveness(result.file, Catalogue::builtIn(), imported, diagnostics);
    CHECK(!std::ranges::any_of(diagnostics.all(),
                               [](Diagnostic const& each) { return each.message.contains("not known"); }));
}

TEST_CASE("Exhaustiveness: small integer types")
{
    auto const armsUpTo = [](int first, int last) {
        auto text = std::string {};
        for (auto const value: std::views::iota(first, last + 1))
            text += std::format("| {} -> 1 ", value);
        return text;
    };
    CHECK(coverageIn(matchOn("u8", armsUpTo(0, 255))).empty());
    CHECK(coverageIn(matchOn("i8", armsUpTo(-128, 127))).empty());
    CHECK(coverageIn(matchOn("u8", armsUpTo(0, 254))).contains("missing: any other value"));
    CHECK(coverageIn(matchOn("u8", armsUpTo(0, 255) + "| _ -> 2")).contains("never reached"));
}

TEST_CASE("Exhaustiveness: try")
{
    constexpr auto Read = std::string_view { "let read (x: i64): result<i64, str> = Ok x\n"
                                             "let find (x: i64): option<i64> = Some x\n" };
    auto const errors = [&](std::string_view source) {
        return coverageIn(std::format("{}{}", Read, source));
    };
    CHECK(errors("let f () = try read 1 with | Error \"a\" -> 2").contains("missing: Error _ -> "));
    CHECK(errors("let f () = try read 1 with | Error _ -> 2").empty());
    CHECK(errors("let f () = try read 1 with | _ -> 2").empty());
    CHECK(errors("let f () = try find 1 with | None -> 2").empty());
    CHECK(errors("let f () = try find 1 with | None -> 2 | _ -> 3").contains("never reached"));

    // The value of `Ok` and `Some` is taken out before.
    CHECK(errors("let f () = try read 1 with | Ok x -> x | Error _ -> 2")
          == "3:30 'try' has no arm for 'Ok': it gives the value in it"
             " -> remove this arm, or use 'match'\n");
    CHECK(errors("let f () = try read 1 with | Ok x -> x")
          == "3:30 'try' has no arm for 'Ok': it gives the value in it"
             " -> remove this arm, or use 'match'\n");
    CHECK(std::ranges::count(errors("let f () = try find 1 with | None | Some _ -> 2"), '\n') == 1);
}

TEST_CASE("Exhaustiveness: patterns that must always fit")
{
    constexpr auto Wrong = std::to_array<std::string_view>({
        "let f (o: option<i64>) =\n    let (Some x) = o\n    x",
        "let f (xs: list<i64>) =\n    let [a; b] = xs\n    a",
        "let f (Some x: option<i64>) = x",
        "let f = fun (0, y) -> y + 1",
        "let f (xs: list<option<i64>>) =\n    for Some x in xs do\n        println x",
        "let f (xs: list<option<i64>>) = [for Some x in xs -> x]",
        "let f (o: option<i64>) = let (Some x) = o in x",
    });
    for (auto const source: Wrong)
    {
        CAPTURE(source);
        auto const found = coverageIn(source);
        CHECK(found.contains("use 'match'"));
        CHECK(std::ranges::count(found, '\n') == 1);
    }
    CHECK(coverageIn(Wrong.front())
          == "2:10 this pattern does not fit every value, missing: None -> use 'match'\n");

    constexpr auto Right = std::to_array<std::string_view>({
        "let f (o: (i64, bool)) =\n    let (a, b) = o\n    a",
        "type Only = | Only of i64\nlet f (Only x) =\n    let (Only y) = Only x\n    y",
        "type Pos = { x: i64; y: i64 }\nlet f { x = a; _ } = a + 1",
        "let f () = 1",
        "let f = fun (_, y) -> y + 1",
        "let f (xs: list<(i64, i64)>) =\n    for (a, _) in xs do\n        println a",
        "let f (xs: list<(i64, i64)>) = [for (a, _) in xs -> a]",
    });
    for (auto const source: Right)
    {
        CAPTURE(source);
        CHECK(coverageIn(source).empty());
    }
}

TEST_CASE("Exhaustiveness: every match is checked, wherever it stands")
{
    constexpr auto Match = std::string_view { "(match o with | Some _ -> 1)" };
    constexpr auto Places = std::to_array<std::string_view>({
        "let f (o: option<i64>) = 1 + {}",
        "let f (o: option<i64>) = map (fun x -> x + {}) [1]",
        "let f (o: option<i64>) = $\"a{{{}}}\"",
        "let f (o: option<i64>) = & echo ({})",
        "let f (o: option<i64>) = lazy {}",
        "module Inner =\n    let f (o: option<i64>) = {}",
        "let f (o: option<i64>) =\n    match 1 with\n    | n when n > {} -> 1\n    | _ -> 2",
        "let g (o: option<i64>) = 1\nlet P with\n    get (): i64 = let o = Some 1 in {}",
    });
    for (auto const place: Places)
    {
        auto const source = std::vformat(place, std::make_format_args(Match));
        CAPTURE(source);
        CHECK(coverageIn(source).contains("missing: None"));
    }
}

TEST_CASE("Exhaustiveness: an error of inference causes no others")
{
    constexpr auto Sources = std::to_array<std::string_view>({
        "let f (x: i64) =\n    match x with\n    | Some y -> 1",
        "let f (x: i64) =\n    match x with\n    | \"a\" -> 1",
        "let f (x: option<i64>) =\n    match x with\n    | Some -> 1",
        "let f (x: option<i64>) =\n    match x with\n    | Nothing -> 1",
        "let f (x: bool) =\n    match x with\n    | [] -> 1\n    | true -> 2",
        "let f (x: option<i64>) =\n    match x with\n    | None -> 1\n    | Ok y -> 2",
        "let f (x: (i64, i64)) =\n    match x with\n    | (1, 2, 3) -> 1",
        "let f (x: u8) =\n    match x with\n    | 256 -> 1",
    });
    for (auto const source: Sources)
    {
        CAPTURE(source);
        auto const result = inferred(source);
        CHECK(!result.diagnostics.empty());
        auto diagnostics = Diagnostics { "t.endo" };
        checkExhaustiveness(result.file, Catalogue::builtIn(), {}, diagnostics);
        auto const all = diagnostics.all();
        CHECK(messages({ all.begin(), all.end() }).empty());
    }
}

TEST_CASE("Exhaustiveness: large and hostile matches")
{
    auto const seconds = [](std::string const& source, std::string_view expected) {
        auto const result = inferred(source);
        REQUIRE(messages(result.diagnostics).empty());
        return timeOf([&] {
            auto diagnostics = Diagnostics { "t.endo" };
            checkExhaustiveness(result.file, Catalogue::builtIn(), {}, diagnostics);
            auto const all = diagnostics.all();
            auto const text = messages({ all.begin(), all.end() });
            CHECK(text.contains(expected));
            CHECK(text.empty() == expected.empty());
        });
    };
    constexpr auto Limit = 5.0;

    SECTION("many literals")
    {
        auto arms = std::string {};
        for (auto const value: std::views::iota(0, 5000))
            arms += std::format("| {} -> 1 ", value);
        CHECK(seconds(matchOn("i64", arms + "| _ -> 2"), "") < Limit);
        CHECK(seconds(matchOn("i64", arms), "missing: any other value") < Limit);
    }
    SECTION("a table of two unions")
    {
        constexpr auto Count = 40;
        auto source = std::string { "type T =\n" };
        for (auto const index: std::views::iota(0, Count))
            source += std::format("    | C{}\n", index);
        source += "let f (s: (T, T)) =\n    match s with\n";
        for (auto const left: std::views::iota(0, Count))
            for (auto const right: std::views::iota(0, Count))
                if (left != Count - 1 || right != Count - 1)
                    source += std::format("    | (C{}, C{}) -> 1\n", left, right);
        CHECK(seconds(source, "missing: (C39, C39)") < Limit);
        CHECK(seconds(source + "    | _ -> 2\n", "") < Limit);
    }
    SECTION("a long list")
    {
        auto elements = std::string { "1" };
        for ([[maybe_unused]] auto const index: std::views::iota(0, 3000))
            elements += "; 1";
        CHECK(seconds(matchOn("list<i64>", std::format("| [{}] -> 1 | _ -> 2", elements)), "") < Limit);
        CHECK(seconds(matchOn("list<i64>", std::format("| [{}] -> 1", elements)), "missing: []") < Limit);
    }
    SECTION("the number of combinations doubles with each column")
    {
        constexpr auto Columns = 24;
        auto type = std::string {};
        for (auto const column: std::views::iota(0, Columns))
            type += column == 0 ? "bool" : ", bool";
        auto arms = std::string {};
        for (auto const row: std::views::iota(0, Columns / 2))
        {
            arms += "| (";
            for (auto const column: std::views::iota(0, Columns))
                arms += std::format(
                    "{}{}", column == 0 ? "" : ", ", column % (Columns / 2) == row ? "true" : "_");
            arms += ") -> 1 ";
        }
        auto const valueIn = [](int column) {
            return column < Columns / 2 ? "true" : "false";
        };
        // Arms that differ in two places far from each other cannot be told apart early.
        for (auto const row: std::views::iota(0, Columns / 2))
        {
            arms += "| (";
            for (auto const column: std::views::iota(0, Columns))
                arms += std::format(
                    "{}{}", column == 0 ? "" : ", ", column % (Columns / 2) == row ? valueIn(column) : "_");
            arms += ") -> 1 ";
        }
        CHECK(seconds(matchOn(std::format("({})", type), arms), "too complex to check") < Limit);
    }
}

TEST_CASE("Exhaustiveness: the time grows with the size of the file")
{
    auto const seconds = [](int count) {
        auto source = std::string {};
        for (auto const index: std::views::iota(0, count))
            source += std::format(
                "let f{} (x: option<i64>) =\n    match x with\n    | Some y -> y\n    | None -> 0\n", index);
        auto const result = inferred(source);
        return timeOf([&] {
            auto diagnostics = Diagnostics { "t.endo" };
            checkExhaustiveness(result.file, Catalogue::builtIn(), {}, diagnostics);
            CHECK(diagnostics.all().empty());
        });
    };
    auto const small = seconds(500);
    CHECK(seconds(4000) < (small * 24) + 0.05);
}

TEST_CASE("Exhaustiveness: the deepest patterns")
{
    auto pattern = std::string { "_" };
    auto type = std::string { "i64" };
    for ([[maybe_unused]] auto const level: std::views::iota(0, 100))
    {
        pattern = std::format("Some ({})", pattern);
        type = std::format("option<{}>", type);
    }
    CHECK(coverageIn(matchOn(type, std::format("| {} -> 1", pattern))).contains("missing: None"));
    CHECK(coverageIn(matchOn(type, std::format("| {} -> 1 | _ -> 2", pattern))).empty());
}

TEST_CASE("Exhaustiveness: the programs of the corpus")
{
    /// The programs with a mistake that this check finds; it finds none in the others.
    constexpr auto Wrong = std::to_array<WrongProgram>({
        { .name = "docs/missing_case.endo", .message = "missing: Triangle _" },
        { .name = "errors/let_that_may_not_fit.endo", .message = "missing: []" },
        { .name = "errors/non_exhaustive_match.endo", .message = "missing: None" },
        { .name = "errors/ok_in_try.endo", .message = "'try' has no arm for 'Ok'" },
    });
    auto checked = std::size_t { 0 };
    for (auto const& program: syntax::testing::corpus(ENDO_STRICT_TESTS_DIR))
    {
        auto const result = inferred(program.source);
        if (!result.diagnostics.empty())
            continue;
        CAPTURE(program.name);
        auto diagnostics = Diagnostics { "t.endo" };
        checkExhaustiveness(result.file, Catalogue::builtIn(), {}, diagnostics);
        auto const all = diagnostics.all();
        auto const found = messages({ all.begin(), all.end() });
        ++checked;
        auto const* const expected =
            syntax::findRow(Wrong, std::string_view { program.name }, &WrongProgram::name);
        CHECK(found.empty() == (expected == nullptr));
        if (expected != nullptr)
            CHECK(found.contains(expected->message));
    }
    CHECK(checked > 280);
}
