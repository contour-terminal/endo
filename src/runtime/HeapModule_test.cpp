// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/SharedMemory.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <runtime/EngineConfig.hpp>
#include <runtime/RuntimeModule.hpp>
#include <runtime/TestEngine.hpp>

using namespace endo::runtime;
namespace api = isoline::api;

namespace
{

constexpr auto FirstAddress = uint32_t { 256 }; ///< Smaller values have no object.
constexpr auto OwnBlock = uint32_t { 255 };     ///< The number of slots of an object for bytes.

/// Calls itself until the stack is full, and makes and releases objects all the time: a cell that keeps the
/// one before, and bytes. So the stack can also be full inside of the heap.
constexpr auto EndlessProgram = std::string_view { R"((module
  (import "heap" "memory" (memory 1 65536 shared))
  (import "heap" "make" (func $make (param i32) (result i32)))
  (import "heap" "make_bytes" (func $make_bytes (param i32) (result i32)))
  (import "heap" "keep" (func $keep (param i32)))
  (import "heap" "release" (func $release (param i32)))
  (global $lent (mut i32) (i32.const 0))
  (func $deeper (param $list i32)
    (local $cell i32) (local $first i32) (local $second i32) (local $third i32)
    ;; The first ones free all that waits, so the others do not, and the stack can be full at other places.
    (local.set $first (call $make (i32.const 5)))
    (local.set $second (call $make (i32.const 5)))
    ;; This one has a value that somebody still needs afterwards.
    (call $keep (global.get $lent))
    (local.set $third (call $make (i32.const 0x101)))
    (i32.store offset=8 (local.get $third) (global.get $lent))
    (local.set $cell (call $make (i32.const 0x202)))
    (call $release (local.get $first))
    (call $release (local.get $second))
    (call $release (local.get $third))
    (i32.store offset=8 (local.get $cell) (i32.const 7))
    (i32.store offset=16 (local.get $cell) (local.get $list))
    (call $release (call $make_bytes (i32.const 3000)))
    (if (i32.and (local.get $cell) (i32.const 32))
      (then (call $release (local.get $cell)) (local.set $cell (i32.const 0))))
    (call $deeper (local.get $cell))
    (call $release (i32.const 0)))
  (func $run (export "run") (param $before i32) (param $value i32)
    (global.set $lent (local.get $value))
    (if (local.get $before)
      (then (call $run (i32.sub (local.get $before) (i32.const 1)) (local.get $value)))
      (else (call $deeper (i32.const 0)))))
))" };

[[nodiscard]] std::vector<std::byte> asBytes(std::span<std::byte const> bytes)
{
    return { bytes.begin(), bytes.end() };
}

/// @return A module as bytes.
[[nodiscard]] std::vector<std::byte> assemble(std::string_view text)
{
    auto bytes = isoline::text::compileText(text, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    return { bytes->begin(), bytes->end() };
}

/// @return The text of the module, changed so that each call can be the last one: `fuse` says after how many
/// calls the program is aborted. That is where a full stack or a failure can end it, and a full stack alone
/// only ever shows the call that needs the most of it.
[[nodiscard]] std::string withFuse()
{
    auto file = std::ifstream { ENDO_HEAP_FILE, std::ios::binary };
    REQUIRE(file.is_open());
    auto result = std::string {};
    auto line = std::string {};
    auto isHead = false; // whether the last line belongs to the head of a function
    while (std::getline(file, line))
    {
        if (isHead && !line.starts_with("    (local"))
        {
            result += "    (call $burn)\n";
            isHead = false;
        }
        isHead = isHead || line.starts_with("  (func ");
        // The functions of the other module get one in front of them, which burns, too.
        for (auto const* const name: { "$take", "$give" })
            if (line.contains(std::format("(func {} ", name)))
                line.replace(
                    line.find(name), std::string_view { name }.size(), std::format("{}_there", name));
        result += line + "\n";
        if (line.starts_with("  (global $heads"))
            result += R"(
  (global $fuse (export "fuse") (mut i32) (i32.const 0))
  (func $burn
    (if (i32.eqz (global.get $fuse)) (then (return)))
    (global.set $fuse (i32.sub (global.get $fuse) (i32.const 1)))
    (if (i32.eqz (global.get $fuse)) (then (unreachable))))
  (func $take (param i32) (result i32) (call $burn) (call $take_there (local.get 0)))
  (func $give (param i32) (call $burn) (call $give_there (local.get 0)))
)";
    }
    return result;
}

/// The heap of one thread, with what it needs.
class Heap
{
  public:
    /// @param text Another text of the module, if it is not to be the one of endo.
    Heap(api::ExecutionEngine kind, uint64_t mostPages, std::string const& text = {}):
        _engine { configFor(kind) }
    {
        auto const blocks = testing::loadOrSkip(_engine, memoryModule());
        auto const objects =
            testing::loadOrSkip(_engine, text.empty() ? asBytes(heapModule()) : assemble(text));
        auto type = api::MemoryType {};
        type.limits = { .min = 1, .max = 65536 };
        type.sharing = api::Sharing::Shared;
        auto memory = api::SharedMemory::create(_engine, type, { .maxBytes = mostPages * 65536 });
        REQUIRE(memory.has_value());
        _memory.emplace(*std::move(memory));
        auto thread = _engine.prepareThread();
        REQUIRE(thread.has_value());
        _thread.emplace(*std::move(thread));
        auto options = api::StoreOptions {};
        options.stackFit = api::StackFit::FitToThisThread;
        auto store = api::Store::create(_engine, _allocator, options);
        REQUIRE(store.has_value());
        _store = *std::move(store);

        auto imports = api::Imports {};
        imports.define("host", "memory", *_memory);
        auto const below = _store->instantiate(blocks, imports);
        REQUIRE(below.has_value());
        imports.define("memory", "memory", *_memory);
        for (auto const* const name: { "take", "give", "room" })
            imports.define("memory", name, *below->function(name));
        auto instance = _store->instantiate(objects, imports);
        REQUIRE(instance.has_value());
        _instance.emplace(*std::move(instance));
        auto const counting = testing::loadOrSkip(_engine, assemble(R"((module
            (global $countdown (export "countdown") (mut i32) (i32.const 100))
            (func (export "check") (global.set $countdown (i32.const 100)))
            (global (export "era") (mut i32) (i32.const 1))
            (global (export "looking") (mut i32) (i32.const 0))
            (tag (export "failure") (param i32 i32))))"));
        auto const asked = _store->instantiate(counting, imports);
        REQUIRE(asked.has_value());
        imports.define("runtime", "countdown", *asked->global("countdown"));
        imports.define("runtime", "check", *asked->function("check"));
        imports.define("runtime", "era", *asked->global("era"));
        imports.define("runtime", "looking", *asked->global("looking"));
        imports.define("runtime", "failure", *asked->tag("failure"));
        imports.define("heap", "memory", *_memory);
        for (auto const* const name: { "make", "make_cell", "make_bytes", "keep", "release" })
            imports.define("heap", name, *_instance->function(name));
        imports.define("heap", "objects", *_instance->global("objects"));
        auto counted = _store->instantiate(testing::loadOrSkip(_engine, countedModule()), imports);
        REQUIRE(counted.has_value());
        _counted.emplace(*std::move(counted));
        auto const program = testing::loadOrSkip(_engine, assemble(EndlessProgram));
        auto endless = _store->instantiate(program, imports);
        REQUIRE(endless.has_value());
        _endless.emplace(*std::move(endless));
    }

    /// Runs a program that uses the heap until its stack is full.
    /// @param before How much of the stack is in use when it starts.
    /// @param fuse After how many calls inside of the heap it is aborted before that; only with withFuse().
    /// @return What is wrong with a value that the program was only lent; empty if nothing is, or if it
    /// ended.
    [[nodiscard]] std::string abort(uint32_t before, uint32_t fuse = 0)
    {
        constexpr auto Content = uint32_t { 0x12345678 };
        auto const lent = call("make", 1);
        setWord(lent + 8, Content);
        if (fuse != 0)
            REQUIRE(
                _store->setGlobal(*_instance->global("fuse"), api::Value { api::I32 { fuse } }).has_value());
        auto const arguments =
            std::array { api::Value { api::I32 { before } }, api::Value { api::I32 { lent } } };
        if (_store->call(*_endless->function("run"), arguments, {}).has_value())
            return "it was not aborted";
        while (call("sweep", 1000) != 0)
        {
        }
        // What the program has lost can still count as a user.
        if (word(lent) == 0 || word(lent) >= 0x8000'0000 || word(lent + 8) != Content)
            return "the lent value was released";
        // Each user that is left can go, and at least the last one is ours.
        call("release", lent);
        return {};
    }

    /// Calls a function of the module.
    /// @return Its result, or 0 if it has none.
    uint32_t call(std::string_view name, uint32_t argument)
    {
        auto const hasResult = name != "keep" && name != "release";
        auto result = std::array { api::Value { api::I32 {} } };
        auto const function = _instance->function(name);
        REQUIRE(function.has_value());
        REQUIRE(_store
                    ->call(*function,
                           std::array { api::Value { api::I32 { argument } } },
                           std::span { result }.first(hasResult ? 1 : 0))
                    .has_value());
        return hasResult ? std::get<api::I32>(result[0]).bits : 0;
    }

    /// Calls a function of the module that takes nothing and has no result.
    void call(std::string_view name)
    {
        auto const function = _instance->function(name);
        REQUIRE(function.has_value());
        REQUIRE(_store->call(*function, {}, {}).has_value());
    }

    /// Calls `equal` or `order` of counted.wat.
    uint32_t compare(std::string_view name, uint32_t type, uint64_t left, uint64_t right)
    {
        auto result = std::array { api::Value { api::I32 {} } };
        auto const arguments = std::array { api::Value { api::I32 { type } },
                                            api::Value { api::I64 { left } },
                                            api::Value { api::I64 { right } } };
        REQUIRE(_store->call(*_counted->function(name), arguments, result).has_value());
        return std::get<api::I32>(result[0]).bits;
    }

    /// Calls `copied` of counted.wat.
    uint64_t copied(uint32_t type, uint64_t value)
    {
        auto result = std::array { api::Value { api::I64 {} } };
        REQUIRE(_store
                    ->call(*_counted->function("copied"),
                           std::array { api::Value { api::I32 { type } }, api::Value { api::I64 { value } } },
                           result)
                    .has_value());
        return std::get<api::I64>(result[0]).bits;
    }

    void setSlot(uint32_t object, std::size_t index, uint64_t value)
    {
        auto const address = object + 8 + (static_cast<uint32_t>(index) * 8);
        setWord(address, static_cast<uint32_t>(value));
        setWord(address + 4, static_cast<uint32_t>(value >> 32));
    }

    void setBytes(uint32_t address, std::string_view text)
    {
        REQUIRE(_memory->write(address, std::as_bytes(std::span { text })).has_value());
    }

    [[nodiscard]] uint32_t objects()
    {
        auto const value = _store->globalValue(*_instance->global("objects"));
        REQUIRE(value.has_value());
        return std::get<api::I32>(*value).bits;
    }

    void setObjects(uint32_t count)
    {
        REQUIRE(
            _store->setGlobal(*_instance->global("objects"), api::Value { api::I32 { count } }).has_value());
    }

    void fillFreed()
    {
        REQUIRE(_store->setGlobal(*_instance->global("fills"), api::Value { api::I32 { 1 } }).has_value());
    }

    [[nodiscard]] uint32_t word(uint32_t address) const
    {
        auto bytes = std::array<std::byte, 4> {};
        REQUIRE(_memory->read(address, bytes).has_value());
        auto result = uint32_t { 0 };
        std::memcpy(&result, bytes.data(), sizeof(result));
        return result;
    }

    void setWord(uint32_t address, uint32_t value)
    {
        auto bytes = std::array<std::byte, 4> {};
        std::memcpy(bytes.data(), &value, sizeof(value));
        REQUIRE(_memory->write(address, bytes).has_value());
    }

    [[nodiscard]] uint64_t memorySize() const { return _memory->sizeBytes(); }

  private:
    api::Engine _engine;
    std::optional<api::SharedMemory> _memory;
    std::optional<api::ThreadPreparation> _thread;
    api::HeapMemoryAllocator _allocator;
    std::unique_ptr<api::Store> _store;
    std::optional<api::Instance> _instance;
    std::optional<api::Instance> _counted; ///< countedModule()
    std::optional<api::Instance> _endless; ///< EndlessProgram.
};

/// @return Where a slot of an object is.
[[nodiscard]] uint32_t slotOf(uint32_t object, std::size_t index)
{
    return object + 8 + (static_cast<uint32_t>(index) * 8);
}

/// The kinds of types in counted.wat.
enum class TypeKind : uint8_t
{
    Unit,
    Signed,
    Unsigned,
    F32,
    F64,
    Text,
    List,
    Object,
};

/// A type of a random program.
struct TestType
{
    TypeKind kind {};
    uint32_t address = 0;                            ///< Its description.
    TestType const* element = nullptr;               ///< Of a list.
    std::vector<std::vector<TestType const*>> cases; ///< Of an object: the fields of each case.
};

/// A value of such a type, as a model.
struct TestValue
{
    uint64_t bits = 0;            ///< Of a number.
    std::string text;             ///< Of a text.
    std::size_t which = 0;        ///< Of an object: its case.
    std::vector<TestValue> parts; ///< The elements or fields.
};

/// Makes random types and values.
class ValueMaker
{
  public:
    ValueMaker(Heap& heap, uint32_t seed): _heap { heap }, _random { seed } {}

    /// @param depth How many types can be in one another.
    TestType const& type(int depth)
    {
        auto const kind = static_cast<TypeKind>(upTo(depth > 0 ? 8 : 6));
        auto& made = *_types.emplace_back(std::make_unique<TestType>(TestType { .kind = kind }));
        if (kind == TypeKind::List)
            made.element = &type(depth - 1);
        if (kind == TypeKind::Object)
        {
            _around.push_back(&made);
            // The first case has no fields, so that a type that has itself inside comes to an end.
            made.cases.resize(1 + upTo(3));
            for (auto& each: made.cases | std::views::drop(1))
                for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, upTo(4)))
                    each.push_back(upTo(3) == 0 ? _around[upTo(static_cast<uint32_t>(_around.size()))]
                                                : &type(depth - 1));
            _around.pop_back();
        }
        return made;
    }

    /// Writes the descriptions of all types so far.
    void describe()
    {
        for (auto const& type: _types)
            type->address = _heap.call("make_bytes", 8 + (static_cast<uint32_t>(type->cases.size()) * 4)) + 8;
        for (auto const& type: _types)
        {
            _heap.setWord(type->address, static_cast<uint32_t>(type->kind));
            _heap.setWord(type->address + 4,
                          type->element != nullptr ? type->element->address
                                                   : static_cast<uint32_t>(type->cases.size()));
            for (auto const index: std::views::iota(std::size_t { 0 }, type->cases.size()))
            {
                auto const& fields = type->cases[index];
                auto const count = static_cast<uint32_t>(fields.size());
                auto const place = _heap.call("make_bytes", 4 + (count * 4)) + 8;
                _heap.setWord(type->address + 8 + (static_cast<uint32_t>(index) * 4), place);
                _heap.setWord(place, count);
                for (auto const field: std::views::iota(uint32_t { 0 }, count))
                    _heap.setWord(place + 4 + (field * 4), fields[field]->address);
            }
        }
    }

    TestValue value(TestType const& type, int depth)
    {
        auto made = TestValue {};
        switch (type.kind)
        {
            case TypeKind::Unit: break;
            case TypeKind::Signed:
                made.bits = static_cast<uint64_t>(static_cast<int64_t>(upTo(5)) - 2);
                break;
            case TypeKind::Unsigned: made.bits = upTo(4) == 0 ? ~uint64_t { 0 } - upTo(2) : upTo(3); break;
            case TypeKind::F32: made.bits = std::bit_cast<uint32_t>(static_cast<float>(number())); break;
            case TypeKind::F64: made.bits = std::bit_cast<uint64_t>(number()); break;
            case TypeKind::Text:
                for ([[maybe_unused]] auto const each: std::views::iota(uint32_t { 0 }, upTo(4)))
                    made.text += "ab\xC3"[upTo(3)];
                break;
            case TypeKind::List:
                for ([[maybe_unused]] auto const each:
                     std::views::iota(uint32_t { 0 }, depth > 0 ? upTo(4) : 0))
                    made.parts.push_back(value(*type.element, depth - 1));
                break;
            case TypeKind::Object:
                made.which = depth > 0 ? upTo(static_cast<uint32_t>(type.cases.size())) : 0;
                for (auto const* const field: type.cases[made.which])
                    made.parts.push_back(value(*field, depth - 1));
                break;
        }
        return made;
    }

    /// Changes one place of a value, or nothing.
    void change(TestType const& type, TestValue& value)
    {
        if (value.parts.empty() || upTo(4) == 0)
        {
            value = this->value(type, 1);
            return;
        }
        auto const index = upTo(static_cast<uint32_t>(value.parts.size()));
        change(type.element != nullptr ? *type.element : *type.cases[value.which][index], value.parts[index]);
    }

    /// @return What stands for it in a slot. It has one user.
    uint64_t build(TestType const& type, TestValue const& value)
    {
        if (type.kind == TypeKind::Text)
        {
            auto const size = static_cast<uint32_t>(value.text.size());
            auto const text = _heap.call("make_bytes", 8 + size);
            _heap.setSlot(text, 0, size);
            _heap.setBytes(text + 16, value.text);
            return text;
        }
        if (type.kind == TypeKind::List)
        {
            auto list = uint32_t { 0 };
            for (auto const& each: value.parts | std::views::reverse)
            {
                auto const element = build(*type.element, each);
                auto const cell = _heap.call("make", 2 | ((hasObjects(*type.element) ? 0b11U : 0b10U) << 8));
                _heap.setSlot(cell, 0, element);
                _heap.setSlot(cell, 1, list);
                list = cell;
            }
            return list;
        }
        if (type.kind != TypeKind::Object)
            return value.bits;
        if (value.parts.empty())
            return value.which;
        auto slots = std::vector<uint64_t> {};
        auto info = static_cast<uint32_t>(value.parts.size()) | (static_cast<uint32_t>(value.which) << 24);
        for (auto const index: std::views::iota(std::size_t { 0 }, value.parts.size()))
        {
            auto const& field = *type.cases[value.which][index];
            slots.push_back(build(field, value.parts[index]));
            info |= (hasObjects(field) ? 0x100U : 0U) << index;
        }
        auto const object = _heap.call("make", info);
        for (auto const index: std::views::iota(std::size_t { 0 }, slots.size()))
            _heap.setSlot(object, index, slots[index]);
        return object;
    }

    [[nodiscard]] static bool hasObjects(TestType const& type) { return type.kind >= TypeKind::Text; }

    uint32_t upTo(uint32_t end) { return static_cast<uint32_t>(_random() % end); }

  private:
    double number()
    {
        static constexpr auto Numbers = std::array { 0.0,
                                                     -0.0,
                                                     1.5,
                                                     -2.0,
                                                     std::numeric_limits<double>::infinity(),
                                                     std::numeric_limits<double>::quiet_NaN() };
        return Numbers.at(upTo(static_cast<uint32_t>(Numbers.size())));
    }

    Heap& _heap;
    std::mt19937 _random;
    std::vector<std::unique_ptr<TestType>> _types;
    std::vector<TestType const*> _around; ///< Those that the next one is inside of.
};

/// @return Whether two values are equal, by the model.
bool areEqual(TestType const& type, TestValue const& left, TestValue const& right)
{
    switch (type.kind)
    {
        case TypeKind::Unit: return true;
        case TypeKind::Signed:
        case TypeKind::Unsigned: return left.bits == right.bits;
        case TypeKind::F32:
            return std::bit_cast<float>(static_cast<uint32_t>(left.bits))
                   == std::bit_cast<float>(static_cast<uint32_t>(right.bits));
        case TypeKind::F64: return std::bit_cast<double>(left.bits) == std::bit_cast<double>(right.bits);
        case TypeKind::Text: return left.text == right.text;
        case TypeKind::List:
        case TypeKind::Object: break;
    }
    if (left.which != right.which || left.parts.size() != right.parts.size())
        return false;
    return std::ranges::all_of(
        std::views::iota(std::size_t { 0 }, left.parts.size()), [&](std::size_t index) {
            auto const& part = type.element != nullptr ? *type.element : *type.cases[left.which][index];
            return areEqual(part, left.parts[index], right.parts[index]);
        });
}

/// @return How two values of an ordered type compare, by the model: as `order` in counted.wat.
uint32_t orderOf(TestType const& type, TestValue const& left, TestValue const& right)
{
    auto const bits = [](auto const& a, auto const& b) {
        return (a < b ? 1U : 0U) | (a == b ? 2U : 0U) | (a > b ? 4U : 0U);
    };
    switch (type.kind)
    {
        case TypeKind::Signed: return bits(static_cast<int64_t>(left.bits), static_cast<int64_t>(right.bits));
        case TypeKind::Unsigned: return bits(left.bits, right.bits);
        case TypeKind::F32:
            return bits(std::bit_cast<float>(static_cast<uint32_t>(left.bits)),
                        std::bit_cast<float>(static_cast<uint32_t>(right.bits)));
        case TypeKind::F64: return bits(std::bit_cast<double>(left.bits), std::bit_cast<double>(right.bits));
        case TypeKind::Text: return bits(left.text, right.text);
        case TypeKind::Unit:
        case TypeKind::List:
        case TypeKind::Object: break;
    }
    return 0;
}

/// What the model knows of an object.
struct Known
{
    uint32_t users = 1;
    uint32_t info = 0;
    std::vector<uint32_t> slots; ///< The first word of each.
};

/// Does the same to a heap and to a simple model, at random.
class Player
{
  public:
    Player(Heap& heap, uint32_t seed): _heap { heap }, _random { seed } {}

    /// @return What is wrong; empty if nothing is.
    std::string play(int rounds)
    {
        sweep();
        auto const before = _heap.objects(); // what aborted programs have lost
        for (auto const round: std::views::iota(0, rounds))
        {
            auto const what = upTo(10);
            auto wrong = std::string {};
            if (_held.empty() || what < 5)
                wrong = make();
            else if (what < 7)
                keep();
            else if (what < 9)
                release(upTo(static_cast<uint32_t>(_held.size())));
            else
                wrong = checkSome();
            if (!wrong.empty())
                return std::format("round {}: {}", round, wrong);
        }
        sweep();
        for (auto const& [address, known]: _known)
            if (auto const wrong = check(address); !wrong.empty())
                return "at the end: " + wrong;
        while (!_held.empty())
            release(0);
        sweep();
        if (!_known.empty())
            return "the model is wrong";
        auto const left = _heap.objects() - before;
        return left == 0 ? "" : std::format("{} objects are left over", left);
    }

  private:
    /// Frees all that waits. Until then it still counts as a user of its values, which the model does not
    /// know.
    void sweep()
    {
        while (_heap.call("sweep", 1000) != 0)
        {
        }
    }

    uint32_t upTo(uint32_t end) { return static_cast<uint32_t>(_random() % end); }

    std::string make()
    {
        auto known = Known {};
        auto address = uint32_t { 0 };
        if (upTo(8) == 0)
        {
            known.info = OwnBlock;
            known.slots.resize(1 + upTo(300));
            address = _heap.call("make_bytes", static_cast<uint32_t>(known.slots.size()) * 8);
        }
        else
        {
            auto const slots = upTo(6) == 0 ? upTo(254) : upTo(5);
            auto const values =
                static_cast<uint32_t>(_random()) & ((uint32_t { 1 } << std::min(slots, 16U)) - 1);
            known.slots.resize(slots);
            known.info = slots | (values << 8) | (upTo(256) << 24);
            address = _heap.call("make", known.info);
        }
        if (address < FirstAddress || address % 8 != 0)
            return "a wrong address";
        if (_known.contains(address))
            return "an object that is still in use";
        for (auto const index: std::views::iota(std::size_t { 0 }, known.slots.size()))
        {
            auto& slot = known.slots[index];
            slot = static_cast<uint32_t>(_random());
            if (isValue(known, index))
            {
                // A constant, or an object that so gets another user.
                slot = _held.empty() || upTo(4) == 0 ? upTo(FirstAddress)
                                                     : _held[upTo(static_cast<uint32_t>(_held.size()))];
                _heap.call("keep", slot);
                if (slot >= FirstAddress)
                    ++_known.at(slot).users;
            }
            _heap.setWord(slotOf(address, index), slot);
        }
        _known.emplace(address, std::move(known));
        _held.push_back(address);
        return {};
    }

    void keep()
    {
        auto const address = _held[upTo(static_cast<uint32_t>(_held.size()))];
        _heap.call("keep", address);
        ++_known.at(address).users;
        _held.push_back(address);
    }

    void release(std::size_t index)
    {
        auto const address = _held[index];
        _held[index] = _held.back();
        _held.pop_back();
        _heap.call("release", address);
        forget(address);
    }

    /// The model frees at once.
    void forget(uint32_t first)
    {
        auto left = std::vector { first };
        while (!left.empty())
        {
            auto const address = left.back();
            left.pop_back();
            if (address < FirstAddress || --_known.at(address).users != 0)
                continue;
            auto const known = std::move(_known.extract(address).mapped());
            for (auto const index: std::views::iota(std::size_t { 0 }, known.slots.size()))
                if (isValue(known, index))
                    left.push_back(known.slots[index]);
        }
    }

    [[nodiscard]] static bool isValue(Known const& known, std::size_t index)
    {
        return known.info != OwnBlock && index < 16 && ((known.info >> (8 + index)) & 1) != 0;
    }

    std::string checkSome()
    {
        sweep();
        return check(_held[upTo(static_cast<uint32_t>(_held.size()))]);
    }

    [[nodiscard]] std::string check(uint32_t address) const
    {
        auto const& known = _known.at(address);
        if (_heap.word(address) != known.users)
            return std::format("{} users and not {}", _heap.word(address), known.users);
        if (_heap.word(address + 4) != known.info)
            return "another kind";
        for (auto const index: std::views::iota(std::size_t { 0 }, known.slots.size()))
            if (_heap.word(slotOf(address, index)) != known.slots[index])
                return std::format("slot {} has changed", index);
        return {};
    }

    Heap& _heap;
    std::mt19937 _random;
    std::map<uint32_t, Known> _known;
    std::vector<uint32_t> _held; ///< Each user that is no slot.
};

/// The second word of a cell of a list: a number, and the next cell.
constexpr auto Cell = uint32_t { 2 | (0b10U << 8) };

/// @return The first cell of a list.
[[nodiscard]] uint32_t listOf(Heap& heap, int length)
{
    auto list = uint32_t { 0 };
    for (auto const each: std::views::iota(0, length))
    {
        auto const cell = heap.call("make", Cell);
        heap.setWord(slotOf(cell, 0), static_cast<uint32_t>(each));
        heap.setWord(slotOf(cell, 1), list);
        list = cell;
    }
    return list;
}

} // namespace

TEST_CASE("HeapModule.objects_live_as_long_as_somebody_uses_them")
{
    auto const kind = GENERATE(api::ExecutionEngine::Compiled, api::ExecutionEngine::Interpreter);
    auto const seed = GENERATE(uint32_t { 1 }, uint32_t { 2 }, uint32_t { 3 });
    auto heap = Heap { kind, 4096 };
    if (seed == 1)
        heap.fillFreed();
    CHECK_THAT(Player(heap, seed).play(5'000), Catch::Matchers::Equals(""));
    // What is empty can be used again.
    CHECK_THAT(Player(heap, seed + 10).play(2'000), Catch::Matchers::Equals(""));
}

TEST_CASE("HeapModule.the_end_of_a_long_list_comes_in_small_steps")
{
    auto heap = Heap { api::ExecutionEngine::Compiled, 4096 };
    auto const list = listOf(heap, 20'000);
    CHECK(heap.objects() == 20'000);
    heap.call("release", list);
    CHECK(heap.objects() == 20'000);
    // Two for each new object.
    heap.call("make", 1);
    CHECK(heap.objects() == 19'999);
    CHECK(heap.call("sweep", 100) == 1);
    CHECK(heap.objects() == 19'899);
    CHECK(heap.call("sweep", 1'000'000) == 0);
    CHECK(heap.objects() == 1);
}

TEST_CASE("HeapModule.the_same_objects_again_need_no_more_memory")
{
    auto heap = Heap { api::ExecutionEngine::Compiled, 4096 };
    auto const once = [&] {
        heap.call("release", listOf(heap, 20'000));
        while (heap.call("sweep", 1000) != 0)
        {
        }
    };
    once();
    auto const size = heap.memorySize();
    for ([[maybe_unused]] auto const each: std::views::iota(0, 5))
        once();
    CHECK(heap.memorySize() == size);
}

TEST_CASE("HeapModule.there_can_be_too_little_memory")
{
    auto heap = Heap { api::ExecutionEngine::Interpreter, 4 };
    auto list = uint32_t { 0 };
    auto cells = uint32_t { 0 };
    while (auto const cell = heap.call("make", Cell))
    {
        heap.setWord(slotOf(cell, 1), list);
        list = cell;
        ++cells;
    }
    CHECK(cells > 1000);
    CHECK(heap.call("make_bytes", 0x7FFF'FFF1) == 0);
    CHECK(heap.call("make_bytes", 1'000'000) == 0);
    CHECK(heap.objects() == cells);
    // What is released can be used again.
    heap.call("release", list);
    CHECK(heap.call("make", Cell) != 0);
}

TEST_CASE("HeapModule.a_program_that_is_aborted_leaves_the_heap_whole")
{
    auto const kind = GENERATE(api::ExecutionEngine::Compiled, api::ExecutionEngine::Interpreter);
    auto heap = Heap { kind, 32768 };
    heap.fillFreed();
    for (auto const each: std::views::iota(uint32_t { 0 }, uint32_t { 20 }))
    {
        CAPTURE(each);
        REQUIRE_THAT(heap.abort(each), Catch::Matchers::Equals(""));
        auto const wrong = Player { heap, each }.play(100);
        REQUIRE_THAT(wrong, Catch::Matchers::Equals(""));
    }
}

TEST_CASE("HeapModule.values_in_a_circle_are_found")
{
    // Random cells and records that lead to each other. A model says which of them somebody can still reach.
    struct Node
    {
        uint32_t address;
        bool isCell;
        uint32_t users;                   // from outside
        std::array<std::size_t, 3> leads; // to other nodes; a cell has only the first one
    };

    constexpr auto Nowhere = std::numeric_limits<std::size_t>::max();
    constexpr auto RecordInfo = uint32_t { 0x703 };
    constexpr auto CellInfo = uint32_t { 0x101 };

    auto heap = Heap { GENERATE(api::ExecutionEngine::Compiled, api::ExecutionEngine::Interpreter), 4096 };
    heap.fillFreed();
    auto const seed = GENERATE(uint32_t { 1 }, uint32_t { 2 }, uint32_t { 3 });
    auto random = std::mt19937 { seed };
    auto nodes = std::map<std::size_t, Node> {};
    auto next = std::size_t { 0 };
    auto const below = [&](std::size_t limit) {
        return static_cast<std::size_t>(random()) % limit;
    };
    auto const anyNode = [&] {
        auto held = std::vector<std::size_t> {};
        for (auto const& [number, node]: nodes)
            if (node.users != 0)
                held.push_back(number);
        return held.empty() ? Nowhere : held[below(held.size())];
    };
    auto const addressOf = [&](std::size_t number) {
        return number == Nowhere ? uint32_t { 0 } : nodes.at(number).address;
    };
    auto const forgetUnreachable = [&] {
        auto found = std::set<std::size_t> {};
        auto open = std::vector<std::size_t> {};
        for (auto const& [number, node]: nodes)
            if (node.users != 0)
                open.push_back(number);
        while (!open.empty())
        {
            auto const number = open.back();
            open.pop_back();
            if (!found.insert(number).second)
                continue;
            for (auto const lead: nodes.at(number).leads)
                if (lead != Nowhere)
                    open.push_back(lead);
        }
        std::erase_if(nodes, [&](auto const& entry) { return !found.contains(entry.first); });
    };
    auto const isWhole = [&] {
        return std::ranges::all_of(nodes, [&](auto const& entry) {
            auto const& node = entry.second;
            auto users = node.users;
            for (auto const& [number, other]: nodes)
                users += static_cast<uint32_t>(std::ranges::count(other.leads, entry.first));
            auto const slots = std::views::iota(uint32_t { 0 }, node.isCell ? 1U : 3U);
            return heap.word(node.address) == users && std::ranges::all_of(slots, [&](uint32_t slot) {
                       return heap.word(node.address + 8 + (slot * 8)) == addressOf(node.leads.at(slot));
                   });
        });
    };

    for ([[maybe_unused]] auto const round: std::views::iota(0, 60))
    {
        for ([[maybe_unused]] auto const step: std::views::iota(0, 60))
        {
            auto const what = below(8);
            auto const one = anyNode();
            if (what < 4 || one == Nowhere)
            {
                auto const isCell = what != 0;
                auto node = Node { .address = heap.call(isCell ? "make_cell" : "make",
                                                        isCell ? CellInfo : RecordInfo),
                                   .isCell = isCell,
                                   .users = 1,
                                   .leads = { Nowhere, Nowhere, Nowhere } };
                for (auto const slot: std::views::iota(uint32_t { 0 }, isCell ? 1U : 3U))
                {
                    auto const lead = below(3) == 0 ? Nowhere : anyNode();
                    heap.call("keep", addressOf(lead));
                    heap.setSlot(node.address, slot, addressOf(lead));
                    node.leads.at(slot) = lead;
                }
                nodes.emplace(next++, node);
            }
            else if (what < 6 && nodes.at(one).isCell)
            {
                auto const lead = anyNode();
                heap.call("keep", addressOf(lead));
                auto const before = std::exchange(nodes.at(one).leads.front(), lead);
                heap.setSlot(nodes.at(one).address, 0, addressOf(lead));
                heap.call("release", addressOf(before));
            }
            else
            {
                --nodes.at(one).users;
                heap.call("release", nodes.at(one).address);
            }
        }
        heap.call("collect");
        while (heap.call("sweep", 1000) != 0)
        {
        }
        forgetUnreachable();
        REQUIRE(heap.objects() == nodes.size());
        REQUIRE(isWhole());
    }
    // Something was left each time, so that both kinds were there.
    CHECK(nodes.size() > 10);
}

TEST_CASE("HeapModule.circles_do_not_need_more_and_more_memory")
{
    auto heap = Heap { GENERATE(api::ExecutionEngine::Compiled, api::ExecutionEngine::Interpreter), 64 };
    // Nobody calls `collect` here, and all of them together need more memory than there is.
    for ([[maybe_unused]] auto const round: std::views::iota(0, 200'000))
    {
        auto const cell = heap.call("make_cell", 0x101);
        REQUIRE(cell != 0);
        auto const record = heap.call("make", 0x101);
        REQUIRE(record != 0);
        heap.setSlot(record, 0, cell);
        heap.setSlot(cell, 0, record);
    }
    CHECK(heap.objects() < 20'000);
}

TEST_CASE("HeapModule.more_objects_than_are_counted_are_looked_at_too")
{
    // Those that stay forever, or come from another thread, are not in the count that says how much room is
    // needed.
    auto heap = Heap { GENERATE(api::ExecutionEngine::Compiled, api::ExecutionEngine::Interpreter), 4096 };
    constexpr auto Length = 3000;
    auto const cell = heap.call("make_cell", 0x101);
    auto list = uint32_t { 0 };
    for ([[maybe_unused]] auto const index: std::views::iota(0, Length))
    {
        auto const object = heap.call("make", 0x101);
        heap.setSlot(object, 0, list);
        list = object;
    }
    heap.call("keep", list);
    heap.setSlot(cell, 0, list);
    heap.setObjects(1);
    heap.call("collect");
    CHECK(heap.word(cell) == 1);
    CHECK(heap.word(list) == 2);
    CHECK(heap.word(heap.word(list + 8)) == 1);
}

TEST_CASE("HeapModule.each_call_can_be_the_last_one")
{
    auto heap = Heap { api::ExecutionEngine::Compiled, 32768, withFuse() };
    heap.fillFreed();
    for (auto const fuse: std::views::iota(uint32_t { 1 }, uint32_t { 400 }))
    {
        CAPTURE(fuse);
        REQUIRE_THAT(heap.abort(0, fuse), Catch::Matchers::Equals(""));
        auto const wrong = Player { heap, fuse }.play(60);
        REQUIRE_THAT(wrong, Catch::Matchers::Equals(""));
    }
}

TEST_CASE("CountedModule.random_values_compare_as_in_a_simple_model")
{
    auto const kind = GENERATE(api::ExecutionEngine::Compiled, api::ExecutionEngine::Interpreter);
    auto heap = Heap { kind, 4096 };
    heap.fillFreed();
    auto equals = 0;
    for (auto const seed: std::views::iota(uint32_t { 0 }, uint32_t { 300 }))
    {
        auto maker = ValueMaker { heap, seed };
        auto const& type = maker.type(3);
        maker.describe();
        auto const before = heap.objects();
        for ([[maybe_unused]] auto const each: std::views::iota(0, 10))
        {
            auto const left = maker.value(type, 4);
            auto right = left;
            if (maker.upTo(3) != 0)
                maker.change(type, right);
            auto const a = maker.build(type, left);
            auto const b = maker.build(type, right);
            CAPTURE(seed);
            auto const isEqual = areEqual(type, left, right);
            equals += isEqual ? 1 : 0;
            REQUIRE((heap.compare("equal", type.address, a, b) == 1) == isEqual);
            if (type.kind != TypeKind::Unit && type.kind < TypeKind::List)
                REQUIRE(heap.compare("order", type.address, a, b) == orderOf(type, left, right));
            if (ValueMaker::hasObjects(type))
            {
                heap.call("release", static_cast<uint32_t>(a));
                heap.call("release", static_cast<uint32_t>(b));
            }
            while (heap.call("sweep", 1000) != 0)
            {
            }
            // Both were only lent, and what was needed to compare them is gone.
            REQUIRE(heap.objects() == before);
        }
    }
    // Otherwise the values say little.
    CHECK(equals > 500);
    CHECK(equals < 2500);
}

TEST_CASE("CountedModule.copies_for_other_threads_share_nothing")
{
    auto const kind = GENERATE(api::ExecutionEngine::Compiled, api::ExecutionEngine::Interpreter);
    auto heap = Heap { kind, 4096 };
    heap.fillFreed();
    auto const sweepAll = [&] {
        while (heap.call("sweep", 1000) != 0)
        {
        }
    };
    auto equals = 0;
    for (auto const seed: std::views::iota(uint32_t { 0 }, uint32_t { 300 }))
    {
        auto maker = ValueMaker { heap, seed };
        auto const& type = maker.type(3);
        maker.describe();
        auto const before = heap.objects();
        for ([[maybe_unused]] auto const each: std::views::iota(0, 10))
        {
            CAPTURE(seed);
            auto const model = maker.value(type, 5);
            auto const original = maker.build(type, model);
            auto const objects = heap.objects();
            auto const copy = heap.copied(type.address, original);
            sweepAll();
            // What it needed is gone, and there is one more object for each of the value.
            REQUIRE(heap.objects() == objects + (objects - before));
            // The original ends first, and what it had is filled.
            if (ValueMaker::hasObjects(type))
                heap.call("release", static_cast<uint32_t>(original));
            sweepAll();
            auto const again = maker.build(type, model);
            // Not if there is a NaN inside.
            auto const isEqual = areEqual(type, model, model);
            equals += isEqual ? 1 : 0;
            REQUIRE((heap.compare("equal", type.address, copy, again) == 1) == isEqual);
            if (ValueMaker::hasObjects(type))
            {
                heap.call("release", static_cast<uint32_t>(copy));
                heap.call("release", static_cast<uint32_t>(again));
            }
            sweepAll();
            REQUIRE(heap.objects() == before);
        }
    }
    // Otherwise the values say little.
    CHECK(equals > 2000);
}

TEST_CASE("CountedModule.long_and_deep_values_need_no_stack")
{
    auto heap = Heap { api::ExecutionEngine::Compiled, 32768 };
    // A list whose element is such a list again, and so on.
    auto const type = heap.call("make_bytes", 8) + 8;
    heap.setWord(type, static_cast<uint32_t>(TypeKind::List));
    heap.setWord(type + 4, type);
    auto const deep = [&] {
        auto value = uint32_t { 0 };
        for ([[maybe_unused]] auto const each: std::views::iota(0, 50'000))
        {
            auto const cell = heap.call("make", 0x302);
            heap.setSlot(cell, 0, value);
            heap.setSlot(cell, 1, 0);
            value = cell;
        }
        return value;
    };
    auto const left = deep();
    auto const right = deep();
    auto const copy = heap.copied(type, left);
    REQUIRE(copy != left);
    CHECK(heap.compare("equal", type, copy, right) == 1);
    CHECK(heap.compare("equal", type, left, right) == 1);
    CHECK(heap.compare("equal", type, left, 0) == 0);
}
