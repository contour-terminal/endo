// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <limits>
#include <string_view>

#include <runtime/natives/Calendar.hpp>

using namespace endo::runtime;

namespace
{

/// A number and its text.
struct Row
{
    int64_t number = 0;
    std::string_view expected;
};

} // namespace

TEST_CASE("natives.Calendar.fromEpoch")
{
    CHECK(natives::dateTimeFromEpoch(1'700'000'000)
          == natives::DateTime { .year = 2023,
                                 .month = 11,
                                 .day = 14,
                                 .hour = 22,
                                 .minute = 13,
                                 .second = 20,
                                 .epoch = 1'700'000'000 });
    CHECK(natives::dateTimeFromEpoch(-1)
          == natives::DateTime {
              .year = 1969, .month = 12, .day = 31, .hour = 23, .minute = 59, .second = 59, .epoch = -1 });
}

TEST_CASE("natives.Calendar.formatDateTime")
{
    for (auto const& [epoch, expected]: {
             Row { .number = 0, .expected = "1970-01-01 00:00:00" },
             Row { .number = -1, .expected = "1969-12-31 23:59:59" },
             Row { .number = 951'782'400, .expected = "2000-02-29 00:00:00" },
             Row { .number = 4'107'542'400, .expected = "2100-03-01 00:00:00" },
             Row { .number = -62'135'596'800, .expected = "0001-01-01 00:00:00" },
             Row { .number = -62'135'596'801, .expected = "0000-12-31 23:59:59" },
             Row { .number = -62'167'219'201, .expected = "-0001-12-31 23:59:59" },
             Row { .number = std::numeric_limits<int64_t>::max(), .expected = "292277026596-12-04 15:30:07" },
             Row { .number = std::numeric_limits<int64_t>::min(),
                   .expected = "-292277022657-01-27 08:29:52" },
         })
    {
        INFO(epoch);
        CHECK(natives::formatDateTime(epoch) == expected);
    }
}

TEST_CASE("natives.Calendar.formatTimeSpan")
{
    for (auto const& [milliseconds, expected]: {
             Row { .number = 0, .expected = "0ms" },
             Row { .number = 5'400'000, .expected = "1h 30m" },
             Row { .number = 90'061'001, .expected = "1d 1h 1m 1s 1ms" },
             Row { .number = -90'000, .expected = "-1m 30s" },
             Row { .number = std::numeric_limits<int64_t>::min(),
                   .expected = "-106751991167d 7h 12m 55s 808ms" },
         })
    {
        INFO(milliseconds);
        CHECK(natives::formatTimeSpan(milliseconds) == expected);
    }
}
