// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <utility>

#include <runtime/RuntimeModule.hpp>

namespace endo::runtime
{

namespace
{
    /// What users read about a check of the runtime module.
    struct CheckText
    {
        RuntimeCheck check;    ///< The check.
        std::string_view text; ///< What users read.
    };

    constexpr auto CheckTexts = std::array {
        CheckText { .check = RuntimeCheck::LazyNeedsItself, .text = "a lazy value needs its own value" },
        CheckText { .check = RuntimeCheck::ValueReleased,
                    .text = "a value is used that the shell has released" },
        CheckText { .check = RuntimeCheck::LockBroken,
                    .text = "a lock is broken, since a change to what it guards was stopped in the middle" },
        CheckText { .check = RuntimeCheck::LockOrder,
                    .text = "a lock is taken while another one with the same or a higher level is held" },
        CheckText { .check = RuntimeCheck::LockLevel,
                    .text = "the level of a lock is a number from 0 to 4294967294" },
    };
} // namespace

std::optional<std::string_view> describeRuntimeCheck(int32_t module, int32_t check) noexcept
{
    if (module != RuntimeModuleNumber)
        return std::nullopt;
    auto const rows = std::span { CheckTexts };
    auto const row = std::ranges::find(
        rows, check, [](CheckText const& it) { return int32_t { std::to_underlying(it.check) }; });
    return row != rows.end() ? std::optional { row->text } : std::nullopt;
}

} // namespace endo::runtime
