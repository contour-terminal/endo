// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <debugger/CountedReader.hpp>

using namespace endo;
using namespace endo::debugger;
using namespace endo::typedtree;

namespace
{

/// Objects that a test has laid out as heap.wat and counted.wat describe them.
class LaidOutMemory final: public IValueMemory
{
  public:
    [[nodiscard]] std::expected<void, OutsideOfMemory> read(uint32_t address,
                                                            std::span<std::byte> into) override
    {
        if (address > _bytes.size() || into.size() > _bytes.size() - address)
            return std::unexpected { OutsideOfMemory {} };
        std::ranges::copy(std::span { _bytes }.subspan(address, into.size()), into.begin());
        return {};
    }

    [[nodiscard]] std::optional<std::string> describedText(uint32_t description, uint64_t slot) override
    {
        return std::format("{} by {}", slot, description);
    }

    /// @param number The number of the case.
    /// @param slots What the object holds.
    /// @return Its address.
    uint64_t object(uint32_t number, std::vector<uint64_t> const& slots)
    {
        auto const address = _bytes.size();
        put(uint32_t { 1 });
        put(static_cast<uint32_t>(slots.size()) | (number << 24U));
        for (auto const slot: slots)
            put(slot);
        return address;
    }

    uint64_t text(std::string_view content)
    {
        auto const address = object(0, { content.size() });
        std::ranges::copy(std::as_bytes(std::span { content }), std::back_inserter(_bytes));
        _bytes.resize((_bytes.size() + 7) / 8 * 8);
        return address;
    }

    uint64_t list(std::vector<uint64_t> const& elements)
    {
        auto rest = uint64_t { 0 };
        for (auto const element: elements | std::views::reverse)
            rest = object(0, { element, rest });
        return rest;
    }

  private:
    template <typename Number>
    void put(Number number)
    {
        std::ranges::copy(std::as_bytes(std::span { &number, 1 }), std::back_inserter(_bytes));
    }

    std::vector<std::byte> _bytes = std::vector<std::byte>(256); ///< No object has a smaller address.
};

/// Types, and the reader for them.
struct Scene
{
    TypeId of(Type type) { return tables.types.intern(std::move(type)); }

    TypeId of(Primitive primitive) { return of(PrimitiveType { primitive }); }

    CountedValue value(TypeId type, uint64_t slot)
    {
        return { .type = { .tables = &tables, .id = type }, .slot = slot };
    }

    std::string text(TypeId type, uint64_t slot)
    {
        return CountedReader { memory }.textOf(value(type, slot));
    }

    LaidOutMemory memory;
    codegen::DebugTables tables;
};

} // namespace

TEST_CASE("CountedReader.numbers", "[debugger]")
{
    auto scene = Scene {};
    CHECK(scene.text(scene.of(Primitive::I64), std::bit_cast<uint64_t>(int64_t { -7 })) == "-7");
    CHECK(scene.text(scene.of(Primitive::I32), std::bit_cast<uint64_t>(int64_t { -7 })) == "-7");
    CHECK(scene.text(scene.of(Primitive::U64), ~uint64_t { 0 }) == "18446744073709551615");
    CHECK(scene.text(scene.of(Primitive::U8), 200) == "200");
    CHECK(scene.text(scene.of(Primitive::F64), std::bit_cast<uint64_t>(1.5)) == "1.5");
    CHECK(scene.text(scene.of(Primitive::F32), std::bit_cast<uint32_t>(0.25F)) == "0.25");
    CHECK(scene.text(scene.of(Primitive::Bool), 1) == "true");
    CHECK(scene.text(scene.of(Primitive::Unit), 77) == "()");
}

TEST_CASE("CountedReader.bigints", "[debugger]")
{
    auto scene = Scene {};
    auto const words = [&](std::vector<uint32_t> const& all) {
        auto bytes = std::string(all.size() * sizeof(uint32_t), '\0');
        std::ranges::copy(std::as_bytes(std::span { all }),
                          std::as_writable_bytes(std::span { bytes }).begin());
        return scene.text(scene.of(Primitive::BigInt), scene.memory.text(bytes));
    };
    CHECK(words({ 0 }) == "0");
    CHECK(words({ 1, 5 }) == "-5");
    CHECK(words({ 0, 0, 1 }) == "4294967296");
    CHECK(words({ 0, 0, 0, 1 }) == "18446744073709551616");
    CHECK(words({ 0, 1'000'000'000 }) == "1000000000");
}

TEST_CASE("CountedReader.texts", "[debugger]")
{
    auto scene = Scene {};
    auto const str = scene.of(Primitive::Str);
    CHECK(scene.text(str, scene.memory.text("a \"b\"")) == R"("a \"b\"")");
    CHECK(scene.text(str, scene.memory.text("")) == R"("")");
    auto const shown = scene.text(str, scene.memory.text(std::string(100'000, 'x')));
    CHECK(shown == "\"" + std::string(MaxValueLength - 1, 'x') + "…");
}

TEST_CASE("CountedReader.lists", "[debugger]")
{
    auto scene = Scene {};
    auto const numbers = scene.of(ListType { scene.of(Primitive::I64) });
    auto const list = scene.memory.list({ 1, 2, 3 });
    CHECK(scene.text(numbers, 0) == "[]");
    CHECK(scene.text(numbers, list) == "[1; 2; 3]");
    auto const parts = CountedReader { scene.memory }.partsOf(scene.value(numbers, list), 1, 5);
    REQUIRE(parts.size() == 2);
    CHECK(parts[0].name == "[1]");
    CHECK(parts[0].value.slot == 2);
    CHECK(parts[1].name == "[2]");
}

TEST_CASE("CountedReader.tuples_options_and_cells", "[debugger]")
{
    auto scene = Scene {};
    auto const i64 = scene.of(Primitive::I64);
    auto const str = scene.of(Primitive::Str);
    auto const pair = scene.of(TupleType { { i64, str } });
    auto const both = scene.memory.object(0, { 4, scene.memory.text("x") });
    CHECK(scene.text(pair, both) == R"((4, "x"))");
    CHECK(scene.text(scene.of(OptionType { pair }), scene.memory.object(0, { both })) == R"(Some (4, "x"))");
    CHECK(scene.text(scene.of(OptionType { pair }), 1) == "None");
    CHECK(scene.text(scene.of(ResultType { i64, str }), scene.memory.object(1, { scene.memory.text("no") }))
          == R"(Error "no")");
    auto const cell = scene.of(RefType { i64 });
    auto const content = scene.memory.object(0, { 9 });
    CHECK(scene.text(cell, content) == "ref 9");
    CHECK(CountedReader { scene.memory }.partsOf(scene.value(cell, content), 0, 10).front().name == "value");
}

TEST_CASE("CountedReader.declared_types", "[debugger]")
{
    auto scene = Scene {};
    auto const i64 = scene.of(Primitive::I64);
    auto const variable = scene.of(TypeVariable { 0 });
    // type Tree<'a> = Leaf | Node of 'a * list<Tree<'a>>, whose inner list is generic
    auto const inner = scene.of(NamedType { .module = "", .name = "Tree", .arguments = { variable } });
    scene.tables.declared[{ "", "Tree" }] = {
        { .caseName = "Leaf", .types = {}, .names = {} },
        { .caseName = "Node", .types = { variable, scene.of(ListType { inner }) }, .names = { "", "" } },
    };
    scene.tables.declared[{ "", "Point" }] = {
        { .caseName = "", .types = { i64, i64 }, .names = { "x", "y" } }
    };
    scene.tables.declared[{ "builtin", "Lock" }] = {};

    auto const tree = scene.of(NamedType { .module = "", .name = "Tree", .arguments = { i64 } });
    auto const small = scene.memory.object(1, { 2, 0 });
    auto const large = scene.memory.object(1, { 1, scene.memory.list({ small, 0 }) });
    CHECK(scene.text(tree, 0) == "Leaf");
    CHECK(scene.text(tree, large) == "Node (1, [Node (2, []); Leaf])");

    auto const point = scene.of(NamedType { .module = "", .name = "Point", .arguments = {} });
    auto const value = scene.memory.object(0, { 3, 4 });
    CHECK(scene.text(point, value) == "{ x = 3; y = 4 }");
    CHECK(CountedReader { scene.memory }.partsOf(scene.value(point, value), 1, 1).front().name == "y");
    CHECK(scene.text(scene.of(NamedType { .module = "builtin", .name = "Lock", .arguments = {} }), 12)
          == "<Lock>");
}

TEST_CASE("CountedReader.the_parts_behind_the_first_15_are_in_another_object", "[debugger]")
{
    auto scene = Scene {};
    auto const wide = scene.of(TupleType { std::vector(17, scene.of(Primitive::I64)) });
    auto slots = std::views::iota(uint64_t { 1 }, uint64_t { 16 }) | std::ranges::to<std::vector>();
    slots.push_back(scene.memory.object(0, { 16, 17 }));
    CHECK(scene.text(wide, scene.memory.object(0, slots))
          == "(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17)");
}

TEST_CASE("CountedReader.the_program_writes_what_only_it_knows_the_type_of", "[debugger]")
{
    auto scene = Scene {};
    auto const variable = scene.of(TypeVariable { 0 });
    auto list = scene.value(scene.of(ListType { variable }), scene.memory.list({ 5 }));
    list.type.variables = std::make_shared<std::vector<TypeInScope> const>(
        std::vector { TypeInScope { .tables = &scene.tables, .id = variable, .description = 80 } });
    CHECK(CountedReader { scene.memory }.textOf(list) == "[5 by 80]");
}

TEST_CASE("CountedReader.what_cannot_be_read_is_said_to_be_so", "[debugger]")
{
    auto scene = Scene {};
    auto const i64 = scene.of(Primitive::I64);
    constexpr auto Nowhere = uint64_t { 0xdddd'dddd };
    CHECK(scene.text(scene.of(Primitive::Str), Nowhere) == Unreadable);
    CHECK(scene.text(scene.of(TupleType { { i64, i64 } }), Nowhere) == Unreadable);
    CHECK(scene.text(scene.of(ListType { i64 }), Nowhere) == "[]" + std::string { Unreadable });
    CHECK(scene.text(scene.of(TypeVariable { 0 }), 5) == Unreadable);
    CHECK(CountedReader { scene.memory }
              .partsOf(scene.value(scene.of(RefType { i64 }), Nowhere), 0, 9)
              .empty());
}

TEST_CASE("CountedReader.deep_and_long_values_end", "[debugger]")
{
    auto scene = Scene {};
    auto type = scene.of(Primitive::I64);
    auto value = uint64_t { 1 };
    for ([[maybe_unused]] auto const each: std::views::iota(0, 50))
    {
        type = scene.of(OptionType { type });
        value = scene.memory.object(0, { value });
    }
    CHECK(scene.text(type, value).ends_with("Some …"));
    // A list that goes round in a circle takes a mistake of endo, and must not stop the debugger.
    auto const numbers = scene.of(ListType { scene.of(Primitive::I64) });
    auto const circle = scene.memory.object(0, { 7, 256 + (50 * 16) });
    REQUIRE(circle == 256 + (50 * 16));
    CHECK(scene.text(numbers, circle).ends_with("…"));
}
