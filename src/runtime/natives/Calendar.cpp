// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <string>
#include <string_view>

#include <runtime/natives/Calendar.hpp>

namespace endo::runtime::natives
{

namespace
{
    constexpr auto SecondsPerMinute = int64_t { 60 };
    constexpr auto SecondsPerHour = 60 * SecondsPerMinute;
    constexpr auto SecondsPerDay = 24 * SecondsPerHour;

    /// The Gregorian calendar repeats after 400 years, which have this many days.
    constexpr auto YearsPerEra = int64_t { 400 };
    constexpr auto DaysPerEra = int64_t { 146'097 };

    /// The days from 0000-03-01 to 1970-01-01.
    constexpr auto DaysBeforeEpoch = int64_t { 719'468 };

    /// A quotient rounded down, and what is left, which is never negative.
    struct FloorDivision
    {
        int64_t quotient = 0;
        int64_t remainder = 0;
    };

    /// Divides by a positive number.
    constexpr FloorDivision divideDown(int64_t dividend, int64_t divisor)
    {
        auto const quotient = dividend / divisor;
        auto const remainder = dividend % divisor;
        if (remainder < 0)
            return { .quotient = quotient - 1, .remainder = remainder + divisor };
        return { .quotient = quotient, .remainder = remainder };
    }

    /// A part of a duration.
    struct Unit
    {
        uint64_t milliseconds = 1;
        std::string_view name;
    };

    /// From the largest to the smallest.
    constexpr auto Units = std::array {
        Unit { .milliseconds = 86'400'000, .name = "d" }, Unit { .milliseconds = 3'600'000, .name = "h" },
        Unit { .milliseconds = 60'000, .name = "m" },     Unit { .milliseconds = 1'000, .name = "s" },
        Unit { .milliseconds = 1, .name = "ms" },
    };
} // namespace

DateTime dateTimeFromEpoch(int64_t epoch)
{
    auto const [days, secondOfDay] = divideDown(epoch, SecondsPerDay);

    // Years that start in March have their leap day at the end, and their months then follow a simple
    // formula: https://howardhinnant.github.io/date_algorithms.html#civil_from_days
    auto const [era, dayOfEra] = divideDown(days + DaysBeforeEpoch, DaysPerEra);
    auto const yearOfEra =
        (dayOfEra - (dayOfEra / 1'460) + (dayOfEra / 36'524) - (dayOfEra / (DaysPerEra - 1))) / 365;
    auto const dayOfYear = dayOfEra - ((365 * yearOfEra) + (yearOfEra / 4) - (yearOfEra / 100));
    auto const monthFromMarch = ((5 * dayOfYear) + 2) / 153;
    auto const month = monthFromMarch < 10 ? monthFromMarch + 3 : monthFromMarch - 9;

    return DateTime {
        .year = (era * YearsPerEra) + yearOfEra + (month <= 2 ? 1 : 0),
        .month = month,
        .day = dayOfYear - (((153 * monthFromMarch) + 2) / 5) + 1,
        .hour = secondOfDay / SecondsPerHour,
        .minute = secondOfDay % SecondsPerHour / SecondsPerMinute,
        .second = secondOfDay % SecondsPerMinute,
        .epoch = epoch,
    };
}

std::string formatDateTime(int64_t epoch)
{
    auto const time = dateTimeFromEpoch(epoch);
    return std::format("{}{:04}-{:02}-{:02} {:02}:{:02}:{:02}",
                       time.year < 0 ? "-" : "",
                       std::abs(time.year),
                       time.month,
                       time.day,
                       time.hour,
                       time.minute,
                       time.second);
}

std::string formatTimeSpan(int64_t milliseconds)
{
    if (milliseconds == 0)
        return "0ms";
    auto result = std::string { milliseconds < 0 ? "-" : "" };
    // The lowest number has no positive counterpart in its own type.
    auto rest = milliseconds < 0 ? uint64_t { 0 } - static_cast<uint64_t>(milliseconds)
                                 : static_cast<uint64_t>(milliseconds);
    auto separator = std::string_view {};
    for (auto const& unit: Units)
    {
        if (rest >= unit.milliseconds)
        {
            result += std::format("{}{}{}", separator, rest / unit.milliseconds, unit.name);
            separator = " ";
        }
        rest %= unit.milliseconds;
    }
    return result;
}

} // namespace endo::runtime::natives
