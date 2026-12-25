// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <ranges>
#include <string>
#include <thread>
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

/// The memory of a program with at most a number of pages.
[[nodiscard]] api::SharedMemory memoryWith(api::Engine const& engine, uint64_t mostPages)
{
    auto type = api::MemoryType {};
    type.limits = { .min = 1, .max = 65536 };
    type.sharing = api::Sharing::Shared;
    auto memory = api::SharedMemory::create(engine, type, { .maxBytes = mostPages * 65536 });
    REQUIRE(memory.has_value());
    return *std::move(memory);
}

/// What one thread has of the module: an instance in a store of its own.
class Blocks
{
  public:
    Blocks(api::Engine engine, api::Module const& module, api::SharedMemory memory):
        _engine { std::move(engine) }, _memory { std::move(memory) }
    {
        auto thread = _engine.prepareThread();
        if (!thread)
            return;
        _thread.emplace(*std::move(thread));
        auto options = api::StoreOptions {};
        options.stackFit = api::StackFit::FitToThisThread;
        auto store = api::Store::create(_engine, _allocator, options);
        if (!store)
            return;
        _store = *std::move(store);
        auto imports = api::Imports {};
        imports.define("host", "memory", _memory);
        auto instance = _store->instantiate(module, imports);
        if (!instance)
            return;
        _take = instance->function("take");
        _room = instance->function("room");
        _give = instance->function("give");
    }

    /// Whether it can be used.
    [[nodiscard]] bool isReady() const noexcept { return _take && _room && _give; }

    /// The address of a new block, or 0. Nothing if the call failed.
    [[nodiscard]] std::optional<uint32_t> take(uint32_t size) { return call(*_take, size); }

    [[nodiscard]] std::optional<uint32_t> room(uint32_t address) { return call(*_room, address); }

    /// Whether the call did not fail.
    [[nodiscard]] bool give(uint32_t address)
    {
        return _store->call(*_give, std::array { api::Value { api::I32 { address } } }, {}).has_value();
    }

    /// Whether it could be filled. No assertion, since Catch2 cannot have them on several threads.
    [[nodiscard]] bool fill(uint32_t address, uint32_t size, std::byte value)
    {
        auto const bytes = std::vector(size, value);
        return _memory.write(address, bytes).has_value();
    }

    [[nodiscard]] bool holds(uint32_t address, uint32_t size, std::byte value) const
    {
        auto bytes = std::vector<std::byte>(size);
        return _memory.read(address, bytes).has_value()
               && std::ranges::all_of(bytes, [&](std::byte each) { return each == value; });
    }

  private:
    [[nodiscard]] std::optional<uint32_t> call(api::Function const& function, uint32_t argument)
    {
        auto result = std::array { api::Value { api::I32 {} } };
        if (!_store->call(function, std::array { api::Value { api::I32 { argument } } }, result))
            return std::nullopt;
        return std::get<api::I32>(result[0]).bits;
    }

    api::Engine _engine;
    api::SharedMemory _memory;
    std::optional<api::ThreadPreparation> _thread;
    api::HeapMemoryAllocator _allocator;
    std::unique_ptr<api::Store> _store;
    std::optional<api::Function> _take;
    std::optional<api::Function> _room;
    std::optional<api::Function> _give;
};

/// A block that is in use.
struct Used
{
    uint32_t size = 0;
    std::byte value {};
};

/// Takes blocks and gives them back at random, and compares them with a simple model.
/// @return What is wrong; empty if nothing is.
[[nodiscard]] std::string play(Blocks& blocks, uint32_t seed, int rounds)
{
    auto random = std::mt19937 { seed };
    auto used = std::map<uint32_t, Used> {};
    for (auto const round: std::views::iota(0, rounds))
    {
        if (used.empty() || random() % 5 < 3)
        {
            // Small ones mostly, and some around the powers of two.
            auto const near = (uint32_t { 1 } << (random() % 14)) + static_cast<uint32_t>(random() % 4);
            auto const small = static_cast<uint32_t>(random() % 200);
            auto const wanted = random() % 4 == 0 ? std::max(near, uint32_t { 9 }) - 9 : small;
            auto const address = blocks.take(wanted);
            if (!address)
                return "take fails";
            if (*address == 0)
                continue;
            if (*address % 8 != 0 || *address < 256)
                return "a wrong address";
            if (blocks.room(*address).value_or(0) < wanted)
                return "too little room";
            // The blocks in use on both sides must not reach into this one.
            auto const next = used.lower_bound(*address);
            if (next != used.end() && next->first < *address + wanted)
                return "it overlaps the next one";
            if (next != used.begin() && std::prev(next)->first + std::prev(next)->second.size > *address)
                return "it overlaps the one before";
            auto const value = static_cast<std::byte>(random());
            if (!blocks.fill(*address, wanted, value))
                return "a block is not in the memory";
            used.emplace(*address, Used { .size = wanted, .value = value });
            continue;
        }
        auto const found = std::next(used.begin(), static_cast<std::ptrdiff_t>(random() % used.size()));
        if (!blocks.holds(found->first, found->second.size, found->second.value))
            return std::format("round {}: somebody has written into a block", round);
        if (!blocks.give(found->first))
            return "give fails";
        used.erase(found);
    }
    for (auto const& [address, block]: used)
        if (!blocks.holds(address, block.size, block.value) || !blocks.give(address))
            return "a block is broken at the end";
    return {};
}

} // namespace

TEST_CASE("MemoryModule.blocks_never_overlap_and_are_used_again")
{
    auto const kind = GENERATE(api::ExecutionEngine::Compiled, api::ExecutionEngine::Interpreter);
    auto engine = api::Engine { configFor(kind) };
    auto const module = testing::loadOrSkip(engine, memoryModule());
    auto const memory = memoryWith(engine, 1024);
    auto blocks = Blocks { engine, module, memory };
    REQUIRE(blocks.isReady());
    CHECK(play(blocks, 1, 20'000).empty());
    // The same sizes again need no more, since all blocks were given back.
    auto const takeAll = [&] {
        auto addresses = std::vector<uint32_t> {};
        for (auto const size: std::views::iota(uint32_t { 0 }, uint32_t { 3000 }))
            addresses.push_back(blocks.take(size).value_or(0));
        return addresses;
    };
    auto first = takeAll();
    CHECK(std::ranges::none_of(first, [](uint32_t address) { return address == 0; }));
    auto const size = memory.sizeBytes();
    for (auto const address: first)
        CHECK(blocks.give(address));
    auto second = takeAll();
    CHECK(memory.sizeBytes() == size);
    std::ranges::sort(first);
    std::ranges::sort(second);
    CHECK(first == second);
}

TEST_CASE("MemoryModule.there_can_be_too_little_memory")
{
    auto engine = api::Engine { configFor(api::ExecutionEngine::Interpreter) };
    auto const module = testing::loadOrSkip(engine, memoryModule());
    auto const memory = memoryWith(engine, 4);
    auto blocks = Blocks { engine, module, memory };
    REQUIRE(blocks.isReady());
    for (auto const size: { 0x7FFF'FFF8U, 0x7FFF'FFF9U, 0xFFFF'FFFFU, 300'000U })
        CHECK(blocks.take(size) == 0U);
    // What was refused leaves everything as it was.
    auto const first = blocks.take(100'000);
    REQUIRE(first.value_or(0) != 0);
    CHECK(blocks.take(100'000) == 0U);
    CHECK(blocks.give(*first));
    CHECK(blocks.take(100'000) == first);
}

TEST_CASE("MemoryModule.threads_share_the_blocks")
{
    auto const kind = GENERATE(api::ExecutionEngine::Compiled, api::ExecutionEngine::Interpreter);
    auto engine = api::Engine { configFor(kind) };
    auto const module = testing::loadOrSkip(engine, memoryModule());
    auto const memory = memoryWith(engine, 4096);
    auto results = std::array<std::string, 8> {};
    {
        auto threads = std::vector<std::thread> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, results.size()))
            threads.emplace_back([&, index] {
                auto blocks = Blocks { engine, module, memory };
                results.at(index) =
                    blocks.isReady() ? play(blocks, static_cast<uint32_t>(index) + 10, 5'000) : "no instance";
            });
        for (auto& thread: threads)
            thread.join();
    }
    for (auto const& result: results)
        CHECK(result.empty());
}
