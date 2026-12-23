// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <format>
#include <string>
#include <string_view>

#include <frontend/check/RepeatedNames.hpp>
#include <frontend/syntax/Parser.hpp>

using namespace endo::frontend;

namespace
{

/// A source and the repeated names in it, each as `line:column name`.
struct Sample
{
    std::string_view source;
    std::string_view repeated;
};

/// The errors for a source, each as `line:column name`, or in full if it is another one.
[[nodiscard]] std::string repeatedIn(std::string_view source)
{
    auto diagnostics = Diagnostics { "t.endo" };
    auto const file = syntax::parse(std::string { source }, "t.endo", diagnostics);
    reportRepeatedNames(file.statements, diagnostics);

    constexpr auto Start = std::string_view { "the name '" };
    constexpr auto End = std::string_view { "' is given twice" };
    auto text = std::string {};
    for (auto const& diagnostic: diagnostics.all())
    {
        auto message = std::string_view { diagnostic.message };
        if (message.starts_with(Start) && message.ends_with(End))
        {
            message.remove_prefix(Start.size());
            message.remove_suffix(End.size());
        }
        text += std::format(
            "{}{}:{} {}", text.empty() ? "" : ", ", diagnostic.range.line, diagnostic.range.column, message);
    }
    return text;
}

} // namespace

TEST_CASE("RepeatedNames: parameters and patterns give a name once", "[frontend][names]")
{
    constexpr auto Samples = std::to_array<Sample>({
        // Parameters
        { .source = "let f (x: i64) (x: i64): i64 = x", .repeated = "1:17 x" },
        { .source = "let f (x: i64) (y: i64) (x: i64) (x: i64): i64 = x", .repeated = "1:26 x, 1:35 x" },
        { .source = "let f x ...x = x", .repeated = "1:12 x" },
        { .source = "let f (x, y) y = x", .repeated = "1:14 y" },
        { .source = "let g = fun x x -> x", .repeated = "1:15 x" },
        { .source = "let f a = 1\nand g b b = 2", .repeated = "2:9 b" },
        { .source = "let p with get () = 1 and set (v, v) = f v", .repeated = "1:35 v" },
        // Patterns
        { .source = "let (x, x) = p", .repeated = "1:9 x" },
        { .source = "let y =\n    match p with\n    | (a, Some a) -> a\n    | _ -> 0", .repeated = "3:16 a" },
        { .source = "match p with\n| { x; y = x } -> x", .repeated = "2:12 x" },
        { .source = "match p with\n| x :: x -> x", .repeated = "2:8 x" },
        { .source = "match p with\n| Some x as x -> x", .repeated = "2:13 x" },
        { .source = "for (i, i) in xs do\n    f i", .repeated = "1:9 i" },
        // Inside other things
        { .source = "module M =\n    let f x x = x", .repeated = "2:13 x" },
        { .source = "let f x =\n    let g y y = y\n    g x", .repeated = "2:13 y" },
        { .source = "f (fun x -> fun y y -> x)", .repeated = "1:19 y" },
        { .source = "let f x\n    requires g (fun y y -> y)\n  = x", .repeated = "2:23 y" },
        { .source = "let f (x: i64 where g (fun y y -> y)) = x", .repeated = "1:30 y" },
        { .source = "let f x: (i64 where g (fun y y -> y)) = x", .repeated = "1:30 y" },
        { .source = "let h = fun x: (i64 where g (fun y y -> y)) -> x", .repeated = "1:36 y" },
        // Alternatives
        { .source = "match p with\n| (x, (A x | B x)) -> x", .repeated = "2:10 x, 2:16 x" },
        { .source = "match p with\n| ((A x | B x), x) -> x", .repeated = "2:17 x" },
        { .source = "match p with\n| A (x, x) | B x -> x", .repeated = "2:9 x" },
    });
    for (auto const& sample: Samples)
    {
        INFO(sample.source);
        CHECK(repeatedIn(sample.source) == sample.repeated);
    }
}

TEST_CASE("RepeatedNames: what may repeat", "[frontend][names]")
{
    constexpr auto Sources = std::to_array<std::string_view>({
        "let f _ _ = 1",
        "let (_, _) = p",
        "let f f = f",
        "let f x = fun x -> x",
        "let f x =\n    let x = x + 1\n    x",
        "let f x = 1\nlet g x = 2",
        "match p with\n| A x | B x -> x",
        "match p with\n| (A x | B x | C x), y -> x",
        "match p with\n| Some x -> x\n| x -> 1",
        "match p with\n| { x; y } -> x",
        "match p with\n| { x = y; z = x } -> x",
    });
    for (auto const source: Sources)
    {
        INFO(source);
        CHECK(repeatedIn(source).empty());
    }
}

TEST_CASE("RepeatedNames: the hint says what to write", "[frontend][names]")
{
    auto diagnostics = Diagnostics { "t.endo" };
    auto const file = syntax::parse("let f x x = x", "t.endo", diagnostics);
    reportRepeatedNames(file.statements, diagnostics);
    REQUIRE(diagnostics.all().size() == 1);
    CHECK(diagnostics.all().front().hint == "write another name, or '_' for a value that is not needed");
}
