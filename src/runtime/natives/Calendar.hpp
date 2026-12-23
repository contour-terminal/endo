// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>

namespace endo::runtime::natives
{

/// A point in time in UTC, in the Gregorian calendar for all years. The default is the start of 1970.
struct DateTime
{
    int64_t year = 1970; ///< The year before 1 is 0, and the one before that is -1.
    int64_t month = 1;   ///< From 1 to 12.
    int64_t day = 1;     ///< From 1 to 31.
    int64_t hour = 0;    ///< From 0 to 23.
    int64_t minute = 0;  ///< From 0 to 59.
    int64_t second = 0;  ///< From 0 to 59.
    int64_t epoch = 0;   ///< The seconds since the start of 1970, without leap seconds.

    /// Whether two are equal.
    [[nodiscard]] bool operator==(DateTime const&) const noexcept = default;
};

/// @param epoch The seconds since the start of 1970, without leap seconds; any number.
/// @return This time.
[[nodiscard]] DateTime dateTimeFromEpoch(int64_t epoch);

/// @param epoch The seconds since the start of 1970, without leap seconds; any number.
/// @return This time as `2023-11-14 22:13:20`, the year with at least four digits.
[[nodiscard]] std::string formatDateTime(int64_t epoch);

/// @param milliseconds A duration.
/// @return It as `1m 30s`, as docs/internals/typed-tree.md says under "Printing".
[[nodiscard]] std::string formatTimeSpan(int64_t milliseconds);

} // namespace endo::runtime::natives
