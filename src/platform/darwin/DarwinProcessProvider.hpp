// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <functional>

#include <platform/ProcessProvider.hpp>

namespace endo::platform
{

/// macOS implementation of ProcessProvider using sysctl and libproc APIs.
class DarwinProcessProvider final: public ProcessProvider
{
  public:
    /// Asks the system for its processes, as sysctl() does.
    /// @param table Where to write them, or null to ask only for the size.
    /// @param size How many bytes there is room for; afterwards how many they take.
    /// @return 0, or the number of the error, which is ENOMEM if there is not enough room.
    using Question = std::function<int(void* table, std::size_t* size)>;

    /// Asks this system.
    DarwinProcessProvider();

    /// @param question Asks the system.
    explicit DarwinProcessProvider(Question question);

    [[nodiscard]] std::vector<ProcessEntry> listProcesses() const override;

  private:
    Question _question; ///< Asks the system.
};

} // namespace endo::platform

// Backward-compatible alias
namespace endo
{
using endo::platform::DarwinProcessProvider;
} // namespace endo
