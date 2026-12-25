// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>
#include <catch2/matchers/catch_matchers_range_equals.hpp>

#include <cstdint>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <variant>
#include <vector>

#include <frontend/syntax/Natives.hpp>
#include <frontend/syntax/Parser.hpp>

using namespace endo::frontend;
using namespace endo::frontend::syntax;

namespace
{

/// A source with one mistake.
struct NativesMistake
{
    std::string_view source;
    uint32_t line;
    uint32_t column;
    std::string_view message;
};

} // namespace

TEST_CASE("Natives: every kind of line", "[frontend][parser]")
{
    auto diagnostics = Diagnostics { "N.endoi" };
    auto const file = parseNatives(R"(# comment
/// Shifts.
val shiftLeft<'n: integer> : 'n -> i64 -> 'n marks shiftAmount, overflow
val env : str -> option<str> uses env, fs.read
val File.close : FileHandle -> unit
val File.open : str -> FileHandle uses fs.read gives new
val onEnd : (unit -> unit) -> unit keeps
val run : (unit -> FileHandle) -> FileHandle gives new keeps nothing

type FileHandle closed by File.close
type Error = { code: i64; message: str }
type closed = | A of i64
type M.T = | B
val private M.f : i64
val private M.g : list<i64> -> list<i64> gives on
)",
                                   "N.endoi",
                                   diagnostics);
    CHECK_THAT(diagnostics.all(), Catch::Matchers::IsEmpty());

    REQUIRE(file.values.size() == 8);
    CHECK(file.values[0].name.name == "shiftLeft");
    REQUIRE(file.values[0].parameters.size() == 1);
    CHECK(file.values[0].parameters[0].name == "n");
    REQUIRE(file.values[0].marks.size() == 2);
    CHECK(file.values[0].marks[0].name == "shiftAmount");
    CHECK(file.values[0].marks[1].name == "overflow");
    CHECK(file.values[1].name.name == "env");
    CHECK_THAT(file.values[1].marks, Catch::Matchers::IsEmpty());
    auto const* const function = std::get_if<FunctionType>(&file.values[1].type->node);
    REQUIRE(function != nullptr);
    REQUIRE(function->uses.has_value());
    CHECK(function->uses->effects.size() == 2);
    CHECK(file.values[2].name.name == "File.close");
    CHECK(file.values[2].visibility == Visibility::Plain);
    CHECK(file.values[2].gives == NativeGives::Unsure);
    CHECK(file.values[3].gives == NativeGives::New);
    CHECK_FALSE(file.values[3].keeps.has_value());
    CHECK(file.values[4].gives == NativeGives::Unsure);
    CHECK(file.values[4].keeps == NativeKeeps::Arguments);
    CHECK(file.values[5].gives == NativeGives::New);
    CHECK(file.values[5].keeps == NativeKeeps::Nothing);
    CHECK(file.values[6].name.name == "M.f");
    CHECK(file.values[6].visibility == Visibility::Private);
    CHECK(file.values[7].gives == NativeGives::On);

    REQUIRE(file.closedTypes.size() == 1);
    CHECK(file.closedTypes[0].name.name == "FileHandle");
    CHECK(file.closedTypes[0].closedBy.name == "File.close");
    REQUIRE(file.types.size() == 3);
    CHECK(std::get<TypeDecl>(file.types[2]->node).name.name == "M.T");
}

TEST_CASE("Natives: a type can be marked", "[frontend][parser]")
{
    auto diagnostics = Diagnostics { "Natives.endoi" };
    auto const file = parseNatives("gc type N = { x: i64 }\ntype M = { x: i64 }\n", "N.endoi", diagnostics);
    CHECK(diagnostics.all().empty());
    REQUIRE(file.types.size() == 2);
    CHECK(std::get<TypeDecl>(file.types[0]->node).collected.has_value());
    CHECK_FALSE(std::get<TypeDecl>(file.types[1]->node).collected.has_value());
}

TEST_CASE("Natives: mistakes are reported once, with their place", "[frontend][parser]")
{
    auto const mistakes = std::vector<NativesMistake> {
        { .source = "let x = 1", .line = 1, .column = 1, .message = "expected 'val' or 'type'" },
        { .source = "val f 'a", .line = 1, .column = 7, .message = "expected ':'" },
        { .source = "val f :", .line = 1, .column = 8, .message = "expected a type" },
        { .source = "val : i64", .line = 1, .column = 5, .message = "expected the name of the function" },
        { .source = "val f : i64 marks", .line = 1, .column = 18, .message = "expected a kind of mark" },
        { .source = "val f : i64 gives it", .line = 1, .column = 19, .message = "expected 'new' or 'on'" },
        { .source = "val f : i64 -> i64 keeps it",
          .line = 1,
          .column = 26,
          .message = "expected the end of the statement" },
        { .source = "val f : i64 i64",
          .line = 1,
          .column = 13,
          .message = "expected the end of the statement" },
        { .source = "type T closed File.close", .line = 1, .column = 15, .message = "expected 'by'" },
        { .source = "type T closed by",
          .line = 1,
          .column = 17,
          .message = "expected the function that closes it" },
        { .source = "val a : i64\nval b\nval c : i64", .line = 2, .column = 6, .message = "expected ':'" },
    };
    for (auto const& mistake: mistakes)
    {
        INFO(mistake.source);
        auto diagnostics = Diagnostics { "N.endoi" };
        std::ignore = parseNatives(std::string { mistake.source }, "N.endoi", diagnostics);
        REQUIRE(diagnostics.all().size() == 1);
        auto const& error = diagnostics.all().front();
        INFO(error.message);
        CHECK(error.message.contains(mistake.message));
        CHECK(error.file == "N.endoi");
        CHECK(error.range.line == mistake.line);
        CHECK(error.range.column == mistake.column);
    }
}

TEST_CASE("Natives: only such a file has types with a module in the name", "[frontend][parser]")
{
    auto diagnostics = Diagnostics { "t.endo" };
    std::ignore = parse("type M.T = | B", "t.endo", diagnostics);
    REQUIRE(diagnostics.all().size() == 1);
    CHECK(diagnostics.all().front().message.contains("expected '='"));
}
