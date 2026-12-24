// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Compiler.hpp>
#include <codegen/DebugTables.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/NameSection.hpp>
#include <typedtree/Text.hpp>

namespace wasm = isoline::binary;
using namespace endo::codegen;

namespace
{

CompiledModule compiledText(std::string const& text)
{
    auto const tree = endo::typedtree::fromText(text);
    REQUIRE(tree.has_value());
    auto module = compile(*tree, {});
    INFO((module ? std::string {} : module.error().message));
    REQUIRE(module.has_value());
    return *std::move(module);
}

/// @param name One of the trees that the front end has made, with the ranges of its source.
CompiledModule compiledFile(std::string_view name)
{
    auto file = std::ifstream { std::filesystem::path { ENDO_TREES_OF_THE_FRONT_END } / name };
    REQUIRE(file.is_open());
    auto text = std::string { std::istreambuf_iterator<char> { file }, {} };
    // The compiler refuses a function with a condition that nobody checks, which does not matter here.
    constexpr auto Condition = std::string_view { "(notChecked \"requires\")" };
    if (auto const found = text.find(Condition); found != std::string::npos)
        text.replace(found, Condition.size(), "(notChecked)");
    return compiledText(text);
}

/// @return The indices of the functions of that name.
std::vector<uint32_t> functionsNamed(CompiledModule const& module, std::string_view name)
{
    auto const decoded = wasm::decodeModule(module.bytes, isoline::FeatureSet::wasm3());
    REQUIRE(decoded.has_value());
    auto const section =
        std::ranges::find(decoded->customs, wasm::NameSectionName, &wasm::CustomSection::name);
    REQUIRE(section != decoded->customs.end());
    auto const names = wasm::decodeNameSection(section->bytes);
    REQUIRE(names.has_value());
    auto indices = std::vector<uint32_t> {};
    for (auto const& each: names->direct.at(std::to_underlying(wasm::NameKind::Function)))
        if (each.name == name)
            indices.push_back(each.index);
    REQUIRE_FALSE(indices.empty());
    return indices;
}

std::string_view textOf(VariableKind kind)
{
    switch (kind)
    {
        case VariableKind::Local: return "local";
        case VariableKind::Parameter: return "parameter";
        case VariableKind::Captured: return "captured";
    }
    return "?";
}

std::string_view textOf(VariablePlace const& place)
{
    return std::visit(core::Overloaded { [](std::monostate) { return "nowhere"; },
                                         [](InLocal const&) { return "local"; },
                                         [](InFrame const&) { return "frame"; } },
                      place);
}

/// @return What a debugger shows, such as "local n i64".
std::vector<std::string> shownAt(CompiledModule const& module, uint32_t function, SourcePlace place)
{
    auto shown = std::vector<std::string> {};
    for (auto const* const variable: visibleAt(module.debug, function, place))
        shown.push_back(std::format("{} {} {}",
                                    textOf(variable->kind),
                                    variable->name,
                                    variable->runtimeType.empty() ? "?" : variable->runtimeType));
    return shown;
}

using Texts = std::vector<std::string>;

} // namespace

TEST_CASE("DebugTables.variables")
{
    struct Row
    {
        std::string_view function;
        SourcePlace place;
        Texts shown;
    };

    auto const module = compiledFile("loops.tree");
    for (auto const& row: std::vector<Row> {
             // let countdown (start: i64): i64 =
             //     let mut n = start
             { .function = "countdown",
               .place = { .line = 5, .column = 5 },
               .shown = { "parameter start box_i64" } },
             { .function = "countdown",
               .place = { .line = 6, .column = 5 },
               .shown = { "parameter start box_i64", "local n box_i64" } },
             { .function = "countdown",
               .place = { .line = 9, .column = 5 },
               .shown = { "parameter start box_i64", "local n box_i64" } },
             // The variable of a loop, and that of the next one.
             { .function = "total",
               .place = { .line = 14, .column = 9 },
               .shown = { "parameter numbers cell", "local sum ref", "local n box_i64" } },
             { .function = "total",
               .place = { .line = 17, .column = 9 },
               .shown = { "parameter numbers cell", "local sum ref", "local i box_i64" } },
             { .function = "total",
               .place = { .line = 19, .column = 5 },
               .shown = { "parameter numbers cell", "local sum ref" } },
             // fun n -> sum.value <- sum.value + n
             { .function = "total#lambda",
               .place = { .line = 18, .column = 20 },
               .shown = { "parameter n box_i64", "captured sum ref" } },
             // lazy (n * n)
             { .function = "later#lazy",
               .place = { .line = 32, .column = 39 },
               .shown = { "captured n box_i64" } },
             // let rec even … and odd …
             { .function = "even",
               .place = { .line = 35, .column = 47 },
               .shown = { "parameter k box_i64", "captured odd function" } },
             { .function = "parity",
               .place = { .line = 37, .column = 8 },
               .shown = { "parameter n box_i64", "local even function", "local odd function" } },
             // fun y -> fun z -> x + y + z
             { .function = "adder#lambda#lambda",
               .place = { .line = 42, .column = 59 },
               .shown = { "parameter z box_i64", "captured x box_i64", "captured y box_i64" } },
         })
    {
        INFO(row.function << " " << row.place.line << ":" << row.place.column);
        CHECK(shownAt(module, functionsNamed(module, row.function).front(), row.place) == row.shown);
    }
}

TEST_CASE("DebugTables.variables_of_a_sequence")
{
    // The body of a `seq` runs in pieces, so its variables are in an object.
    auto const module = compiledFile("loops.tree");
    auto found = Texts {};
    for (auto const& variable: module.debug.variables)
        if (std::holds_alternative<InFrame>(variable.place))
            found.push_back(
                std::format("{} {} {}", textOf(variable.kind), variable.name, textOf(variable.place)));
    CHECK(found == Texts { "captured last frame", "local i frame" });
}

TEST_CASE("DebugTables.places")
{
    // Each local is one of its function, and has its name there, too.
    auto const module = compiledFile("loops.tree");
    auto count = 0;
    for (auto const& variable: module.debug.variables)
    {
        auto const* const place = std::get_if<InLocal>(&variable.place);
        if (place == nullptr || variable.kind == VariableKind::Captured)
            continue;
        INFO(variable.name);
        CHECK(std::ranges::contains(module.localNames, variable.name, [&](LocalName const& each) {
            return each.function == variable.function && each.local == place->local ? each.name
                                                                                    : std::string {};
        }));
        ++count;
    }
    CHECK(count > 10);
}

TEST_CASE("DebugTables.patterns")
{
    auto const module = compiledFile("shapes.tree");
    auto const area = functionsNamed(module, "area").front();
    // `| Circle r when r > 0.0 -> …`, `| Rect (w, h) -> w * h`
    CHECK(shownAt(module, area, { 15, 21 }) == Texts { "parameter shape object", "local r box_f64" });
    CHECK(shownAt(module, area, { 17, 22 })
          == Texts { "parameter shape object", "local w box_f64", "local h box_f64" });
    CHECK(shownAt(module, area, { 16, 19 }) == Texts { "parameter shape object" });
    // `| (first :: _) as all -> all[0] - first`
    CHECK(shownAt(module, functionsNamed(module, "classify").front(), { 35, 30 }).size() == 3);
    // A number of a type variable has no type of its own.
    CHECK(shownAt(module, functionsNamed(module, "swap").front(), { 41, 38 })
          == Texts { "parameter a ?", "parameter b ?" });
}

TEST_CASE("DebugTables.top_level_values")
{
    auto const module = compiledFile("shapes.tree");
    auto shown = Texts {};
    auto globals = std::vector<uint32_t> {};
    for (auto const& value: module.debug.values)
    {
        shown.push_back(value.name + " " + value.runtimeType);
        REQUIRE(value.global.has_value());
        globals.push_back(*value.global);
        CHECK(std::to_underlying(value.type) < module.debug.types.size());
    }
    CHECK(module.debug.main == functionsNamed(module, "main").front());
    // `let start = { x = Geometry.origin; y = 0 }`
    CHECK(module.debug.values.front().name == "start");
    CHECK(module.debug.values.front().setAt == SourcePlace { .line = 53, .column = 43 });
    CHECK(std::ranges::find(shown, "huge bigint") != shown.end());
    CHECK(std::ranges::find(shown, "tenth box_f32") != shown.end());
    CHECK(std::ranges::find(shown, "label string") != shown.end());
    std::ranges::sort(globals);
    CHECK(std::ranges::adjacent_find(globals) == globals.end());

    // They are what the module says they are.
    auto const decoded = wasm::decodeModule(module.bytes, isoline::FeatureSet::wasm3());
    REQUIRE(decoded.has_value());
    auto const imported = decoded->importedCount(wasm::ExternKind::Global);
    auto const tenth = std::ranges::find(module.debug.values, "tenth", &DebugValue::name);
    CHECK(decoded->globals.at(*tenth->global - imported).type.type.kind == wasm::ValueKind::F32);
}

TEST_CASE("DebugTables.the_same_name_twice")
{
    // let x = 1
    // let u = ()
    // if true then
    //     let x = "a"
    //     x
    // else ""
    // let x = x
    // x
    auto const module = compiledText(R"((tree 3 "a.endo" script
  (types (0 unit) (1 i64) (2 str) (3 bool) (4 (fun 0 1)))
  (uses)
  (function 0 "f" (type 4) (arity 1) (generics) (params (0 "_" 0)) (captures) (notChecked)
    (block 1 @1:1-8:2 (cleanup)
      (let 1 "x" 0 @1:1-1:10 (int 1 1 @1:9-1:10))
      (let 2 "u" 0 @2:1-2:11 (unit 0 @2:9-2:11))
      (let 3 "" 0 @3:1-6:8
        (if 2 @3:1-6:8 (bool true 3 @3:4-3:8)
          (block 2 @4:5-5:6 (cleanup)
            (let 4 "x" 0 @4:5-4:16 (string "a" 2 @4:13-4:16))
            (local 4 2 @5:5-5:6))
          (string "" 2 @6:6-6:8)))
      (let 5 "x" 0 @7:1-7:10 (local 1 1 @7:9-7:10))
      (local 5 1 @8:1-8:2)))
  (main (notChecked) (cleanup))))");
    auto const f = functionsNamed(module, "f").front();
    auto const at = [&](uint32_t line, uint32_t column) {
        auto names = Texts {};
        for (auto const* const variable: visibleAt(module.debug, f, { .line = line, .column = column }))
            names.push_back(std::format("{} {}:{} {}",
                                        variable->name,
                                        variable->visible.line,
                                        variable->runtimeType,
                                        textOf(variable->place)));
        return names;
    };
    CHECK(at(1, 9) == Texts { "_ 1: nowhere" });
    CHECK(at(3, 4) == Texts { "_ 1: nowhere", "x 1:box_i64 local", "u 2: nowhere" });
    CHECK(at(5, 5) == Texts { "_ 1: nowhere", "u 2: nowhere", "x 4:string local" });
    // Behind the block it is the outer one again, also in the definition of the third.
    CHECK(at(7, 9) == Texts { "_ 1: nowhere", "x 1:box_i64 local", "u 2: nowhere" });
    CHECK(at(8, 1) == Texts { "_ 1: nowhere", "u 2: nowhere", "x 7:box_i64 local" });
    // Nothing of the function can be seen from elsewhere.
    CHECK(visibleAt(module.debug, f + 1, { .line = 8, .column = 1 }).empty());
}
