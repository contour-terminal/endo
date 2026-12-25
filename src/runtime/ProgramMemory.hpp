// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <mutex>
#include <optional>

#include <isoline/api/Engine.hpp>
#include <isoline/api/SharedMemory.hpp>

namespace endo::runtime
{

/// The memory that all threads of a program share, for its buffers. It is only there once somebody asks for
/// it, since it takes addresses for all that it can ever have.
class ProgramMemory
{
  public:
    /// Any thread may call this.
    /// @param engine An engine with the configuration of those that use it.
    /// @return The memory, the same for each caller; or why there cannot be one.
    [[nodiscard]] std::expected<isoline::api::SharedMemory, isoline::api::SharedMemoryError> get(
        isoline::api::Engine const& engine);

    /// Any thread may call this.
    /// @return The memory if somebody has asked for it with get().
    [[nodiscard]] std::optional<isoline::api::SharedMemory> existing() const;

  private:
    mutable std::mutex _mutex;
    std::optional<isoline::api::SharedMemory> _memory;
};

} // namespace endo::runtime
