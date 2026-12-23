// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <format>
#include <ranges>
#include <utility>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cache/MacKey.hpp>
#include <runtime/EngineConfig.hpp>
#include <runtime/module/Precompiling.hpp>

namespace endo::runtime
{

namespace api = isoline::api;
namespace cache = isoline::cache;

namespace
{
    /// How many numbers stand on one line of the output.
    constexpr auto NumbersPerLine = std::size_t { 4 };

    /// The key of the seal. Nobody checks the seal: tool and endo come from the same build, and the object is
    /// part of endo's executable. It is constant, so that every run writes the same bytes.
    constexpr auto SealKey = std::array<std::byte, cache::MacKey::Bytes> {};
} // namespace

std::expected<std::vector<std::byte>, NoCode> precompile(std::span<std::byte const> module)
{
    auto const config = configFor(api::ExecutionEngine::Compiled);
    // Code for other features would be refused by machines that have all of the fixed ones.
    if (config.cpuFeatures != FixedCpuFeatures)
        return std::unexpected { NoCode {
            .reason = Precompilation::BuildCpuLacksFeatures,
            .message =
                "the CPU of this machine lacks features that endo's compiled code uses (x86-64-v2)" } };
    auto const engine = api::Engine { config };
    auto payload = engine.precompile(module);
    if (!payload)
        return std::unexpected { NoCode { .reason = Precompilation::Failed,
                                          .message = api::describe(payload.error()) } };
    auto const key = cache::MacKey::fromBytes(SealKey);
    if (!key)
        return std::unexpected { NoCode { .reason = Precompilation::Failed,
                                          .message = "the key of the seal has the wrong size" } };
    return cache::sealObject(
               *key,
               cache::ObjectContents {
                   .source = cache::CoreModuleSource { .moduleHash = cache::hashModule(module) },
                   .identity = engine.identity(),
                   .moduleBytes = module,
                   .payload = *std::move(payload),
               })
        .release();
}

std::string numbersWith(std::string_view name, std::span<std::byte const> bytes)
{
    constexpr auto Size = sizeof(uint64_t);
    // An array cannot be empty.
    auto const count = std::max<std::size_t>((bytes.size() + Size - 1) / Size, 1);
    auto source = std::format("constexpr auto {} = std::array<std::uint64_t, {}> {{\n", name, count);
    for (auto const index: std::views::iota(std::size_t { 0 }, count))
    {
        auto part = std::array<std::byte, Size> {};
        std::ranges::copy(bytes | std::views::drop(index * Size) | std::views::take(Size), part.begin());
        auto number = uint64_t { 0 };
        std::memcpy(&number, part.data(), Size);
        source += std::format("{}0x{:016x},{}",
                              index % NumbersPerLine == 0 ? "    " : " ",
                              number,
                              (index + 1) % NumbersPerLine == 0 || index + 1 == count ? "\n" : "");
    }
    return source + "};\n";
}

} // namespace endo::runtime
