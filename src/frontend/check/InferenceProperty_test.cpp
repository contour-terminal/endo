// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <string_view>
#include <tuple>
#include <utility>

#include <frontend/check/TestInference.hpp>

using namespace endo::frontend;
using namespace endo::frontend::testing;
using Catch::Generators::from_range;

namespace
{

/// A source, and the type of its last definition or everything that is reported.
struct Sample
{
    std::string_view source;
    std::string_view expected;
};

constexpr auto TypeSamples = std::to_array<Sample>({
    // Properties
    { .source = "let mut n = 0\nlet count with get () = n and set v = n <- v\nlet x = count",
      .expected = "i64" },
    { .source = "let mut n = 0\nlet count with get () = n and set v = n <- v", .expected = "i64" },
    { .source = "let mut n = 0\nlet count with set v = n <- v and get () = n\nlet f () = count <- 5",
      .expected = "unit -> unit" },
    { .source = "let width with get () = 80\nlet f x = x + width", .expected = "i64 -> i64" },
    { .source = "let name with set (v: str) = print v\nlet f v = name <- v", .expected = "str -> unit" },
    { .source = "let first with get (): option<i64> = Some ((head [1])? + 1)\nlet x = first",
      .expected = "option<i64>" },
    { .source = "let cell = ref 1\nlet p with get () = cell and set (v: ref<i64>) = ()\nlet f () = p <- cell",
      .expected = "unit -> unit" },
    { .source = "module M =\n    let width with get () = 80\nlet x = M.width", .expected = "i64" },
    { .source = "let twice with get () = (fun (x: i64) -> x * 2)\nlet x = twice 4", .expected = "i64" },

    // The permissions of a file
    { .source = "let f (m: FileMode) = (m.owner, m.group, m.other, m.bits)",
      .expected = "FileMode -> (i64, i64, i64, i64)" },
    { .source = "let f m = FileMode.owner m", .expected = "FileMode -> i64" },
    { .source = "let f (m: FileMode) = m.isReadable", .expected = "FileMode -> bool" },

    // Arithmetic of sizes and times
    { .source = "let x = 5MB + 1KB", .expected = "Size" },
    { .source = "let x = 5min - 1s", .expected = "TimeSpan" },
    { .source = "let x = 5MB * 2", .expected = "Size" },
    { .source = "let x = 2 * 5s", .expected = "TimeSpan" },
    { .source = "let x = 5MB / 2", .expected = "Size" },
    { .source = "let f x = x + 5MB", .expected = "Size -> Size" },
    { .source = "let f x = 5s - x", .expected = "TimeSpan -> TimeSpan" },
    { .source = "let f x = x * 5MB", .expected = "i64 -> Size" },
    { .source = "let f x = 5MB / x", .expected = "i64 -> Size" },
    { .source = "type Wait = TimeSpan where self.milliseconds > 0\nlet f (w: Wait) = w + 1s",
      .expected = "Wait -> TimeSpan" },

    // Exported values
    { .source = "let export X = 5", .expected = "i64" },
    { .source = "let export X = \"a\"", .expected = "str" },
    { .source = "let export X = true", .expected = "bool" },
    { .source = "type Port = i64 where self > 0\nlet export X = Port 80", .expected = "Port" },
});

constexpr auto ErrorSamples = std::to_array<Sample>({
    // Properties
    { .source = "let mut n = 0\nlet count with get () = n and set v = n <- v\ncount <- \"a\"",
      .expected = "3:10 expected i64, got str\n" },
    { .source = "let p with get (): i64 = 1 and set (v: str) = ()",
      .expected = "1:32 'set' takes str, but 'get' gives i64 -> give both the same type\n" },
    { .source = "let p with get (x: i64) = x",
      .expected = "1:12 'get' has one parameter -> write: get () = value\n" },
    { .source = "let p with set (x: i64) = x", .expected = "1:27 expected unit, got i64\n" },
    { .source = "let p with set (x: i64): i64 = x",
      .expected = "1:12 'set' gives no value, but its type is i64 -> remove the type\n" },
    { .source = "let p with get () = ref []\nlet f () = p.value",
      .expected = "1:25 the type of this is not known, only that it is list<'a> -> add a type annotation, as "
                  "in (x: list<i64>)\n" },
    { .source = "let p with get (): list<'a> = []",
      .expected = "1:12 only functions and literals can have the type variable 'a -> write a type in its "
                  "place, such as i64\n" },
    { .source = "let p with get () = 1\nlet x: str = p",
      .expected = "2:14 expected str, got i64 -> convert it with 'toText'\n" },

    // Arithmetic of sizes and times
    { .source = "let x = 5MB + 1", .expected = "1:9 '+' needs Size on both sides, got Size and i64\n" },
    { .source = "let x = 5MB - 1s", .expected = "1:9 '-' needs Size on both sides, got Size and TimeSpan\n" },
    { .source = "let x = 5MB * 5MB", .expected = "1:9 '*' needs Size and i64, got Size and Size\n" },
    { .source = "let x = 5MB * 1.5", .expected = "1:9 '*' needs Size and i64, got Size and f64\n" },
    { .source = "let x = 5MB / 1MB",
      .expected = "1:9 '/' needs Size and i64, got Size and Size -> divide what is in their 'bytes'\n" },
    { .source = "let x = 5 / 1s", .expected = "1:9 '/' needs TimeSpan and i64, got i64 and TimeSpan\n" },
    { .source = "let x = 5MB % 2",
      .expected = "1:9 '%' cannot be used with Size -> calculate with its 'bytes'\n" },
    { .source = "let x = 5s + \"a\"",
      .expected = "1:9 '+' needs TimeSpan on both sides, got TimeSpan and str\n" },

    // Exported values
    { .source = "let export X = [1]",
      .expected = "1:12 an exported value must be a text, a truth value or a number, got list<i64> -> "
                  "convert it with 'toText'\n" },
    { .source = "let export f x = x + 1",
      .expected = "1:12 functions cannot be exported to the environment -> remove 'export'\n" },
    { .source = "let export X = toUpper",
      .expected = "1:12 an exported value must be a text, a truth value or a number, got str -> str\n" },
    { .source = "let export X = exit 1",
      .expected = "1:12 the type of this is not known -> add a type annotation, as in (x: str)\n" },
});

/// @return What is reported for a `?` at the top level of a kind of file.
[[nodiscard]] std::string failingIn(endo::typedtree::FileKind kind)
{
    auto names = resolved("let x = (Some 1)?");
    names.file.kind = kind;
    auto diagnostics = Diagnostics { "t.endo" };
    std::ignore = infer(std::move(names.file), Catalogue::builtIn(), {}, diagnostics);
    return messages({ std::from_range, diagnostics.all() });
}

} // namespace

TEST_CASE("Types of properties, sizes, times and exported values")
{
    auto const& sample = GENERATE(from_range(TypeSamples));
    CAPTURE(sample.source);
    CHECK(lastType(sample.source) == sample.expected);
}

TEST_CASE("Mistakes in properties, sizes, times and exported values")
{
    auto const& sample = GENERATE(from_range(ErrorSamples));
    CAPTURE(sample.source);
    CHECK(typeErrorsIn(sample.source) == sample.expected);
}

TEST_CASE("Scripts and session files can fail at the top level, modules cannot")
{
    using enum endo::typedtree::FileKind;
    CHECK(failingIn(Script).empty());
    CHECK(failingIn(Session).empty());
    CHECK(failingIn(Module) == "1:9 '?' cannot be used in a module, outside of functions -> use 'match'\n");
}

TEST_CASE("A property that is not complete is an error of the parser only")
{
    for (auto const* const source: { "let size with get",
                                     "let size with set",
                                     "let size with get () = 1 and set",
                                     "let size with set = ()",
                                     "let size with" })
    {
        CAPTURE(source);
        auto const reported = typeErrorsIn(source);
        CAPTURE(reported);
        CHECK(std::ranges::count(reported, '\n') == 1);
    }
}
