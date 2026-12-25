// SPDX-License-Identifier: Apache-2.0
#include <utility>

#include <runtime/ProgramMemory.hpp>

namespace endo::runtime
{

namespace api = isoline::api;

std::expected<api::SharedMemory, api::SharedMemoryError> ProgramMemory::get(api::Engine const& engine)
{
    auto const lock = std::scoped_lock { _mutex };
    if (!_memory)
    {
        // As memory.wat declares it.
        auto type = api::MemoryType {};
        type.limits = { .min = 1, .max = 65536 };
        type.sharing = api::Sharing::Shared;
        auto memory = api::SharedMemory::create(engine, type);
        if (!memory)
            return std::unexpected { std::move(memory).error() };
        _memory.emplace(*std::move(memory));
    }
    return *_memory;
}

std::optional<api::SharedMemory> ProgramMemory::existing() const
{
    auto const lock = std::scoped_lock { _mutex };
    return _memory;
}

} // namespace endo::runtime
