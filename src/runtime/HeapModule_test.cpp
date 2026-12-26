// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/SharedMemory.hpp>
#include <isoline/api/Store.hpp>
#include <runtime/EngineConfig.hpp>
#include <runtime/RuntimeModule.hpp>
#include <runtime/TestEngine.hpp>

using namespace endo::runtime;
namespace api = isoline::api;

namespace
{

constexpr auto FirstAddress = uint32_t { 256 }; ///< Smaller values have no object.
constexpr auto OwnBlock = uint32_t { 255 };     ///< The number of slots of an object for bytes.

/// The heap of one thread, with what it needs.
class Heap
{
  public:
    Heap(api::ExecutionEngine kind, uint64_t mostPages): _engine { configFor(kind) }
    {
        auto const blocks = testing::loadOrSkip(_engine, memoryModule());
        auto const objects = testing::loadOrSkip(_engine, heapModule());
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
        for (auto const* const name: { "take", "give" })
            imports.define("memory", name, *below->function(name));
        auto instance = _store->instantiate(objects, imports);
        REQUIRE(instance.has_value());
        _instance.emplace(*std::move(instance));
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

    [[nodiscard]] uint32_t objects()
    {
        auto const value = _store->globalValue(*_instance->global("objects"));
        REQUIRE(value.has_value());
        return std::get<api::I32>(*value).bits;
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
};

/// @return Where a slot of an object is.
[[nodiscard]] uint32_t slotOf(uint32_t object, std::size_t index)
{
    return object + 8 + (static_cast<uint32_t>(index) * 8);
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
                wrong = check(_held[upTo(static_cast<uint32_t>(_held.size()))]);
            if (!wrong.empty())
                return std::format("round {}: {}", round, wrong);
        }
        for (auto const& [address, known]: _known)
            if (auto const wrong = check(address); !wrong.empty())
                return "at the end: " + wrong;
        while (!_held.empty())
            release(0);
        while (_heap.call("sweep", 1000) != 0)
        {
        }
        if (!_known.empty())
            return "the model is wrong";
        return _heap.objects() == 0 ? "" : std::format("{} objects are left over", _heap.objects());
    }

  private:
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
            auto const slots = upTo(6) == 0 ? upTo(255) : upTo(5);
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
    CHECK(Player { heap, seed }.play(5'000).empty());
    // What is empty can be used again.
    CHECK(Player { heap, seed + 10 }.play(2'000).empty());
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
