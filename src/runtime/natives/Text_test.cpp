// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <runtime/natives/Text.hpp>

using namespace endo::runtime;

namespace
{

using Texts = std::vector<std::string>;
using Numbers = std::vector<int64_t>;

/// A call that turns one text into another.
struct Conversion
{
    std::string (*function)(std::string_view) = nullptr;
    std::string_view text;
    std::string_view expected;
};

/// A call that looks for one text in another.
struct Search
{
    bool (*function)(std::string_view, std::string_view) = nullptr;
    std::string_view part;
    std::string_view text;
    bool expected = false;
};

} // namespace

TEST_CASE("natives.Text.conversions")
{
    for (auto const& [function, text, expected]: {
             Conversion { .function = natives::trim, .text = " \t\r\na b\n\r\t ", .expected = "a b" },
             Conversion { .function = natives::trim, .text = " \n", .expected = "" },
             Conversion { .function = natives::trim, .text = "\v\u00A0", .expected = "\v\u00A0" },
             Conversion { .function = natives::toLower, .text = "AZ[Ä", .expected = "az[Ä" },
             Conversion { .function = natives::toUpper, .text = "az{ä", .expected = "AZ{ä" },
         })
    {
        INFO(text);
        CHECK(function(text) == expected);
    }
}

TEST_CASE("natives.Text.searches")
{
    for (auto const& [function, part, text, expected]: {
             Search { .function = natives::contains, .part = "b", .text = "abc", .expected = true },
             Search { .function = natives::contains, .part = "abc", .text = "b", .expected = false },
             Search { .function = natives::contains, .part = "", .text = "", .expected = true },
             Search { .function = natives::startsWith, .part = "ab", .text = "abc", .expected = true },
             Search { .function = natives::startsWith, .part = "bc", .text = "abc", .expected = false },
             Search { .function = natives::startsWith, .part = "", .text = "", .expected = true },
             Search { .function = natives::endsWith, .part = "bc", .text = "abc", .expected = true },
             Search { .function = natives::endsWith, .part = "ab", .text = "abc", .expected = false },
             Search { .function = natives::endsWith, .part = "", .text = "", .expected = true },
         })
    {
        INFO(part << " in " << text);
        CHECK(function(part, text) == expected);
    }
}

TEST_CASE("natives.Text.replace")
{
    CHECK(natives::replace("aa", "b", "aaaxaa") == "baxb");
    CHECK(natives::replace("a", "aa", "aa") == "aaaa");
    CHECK(natives::replace("", "b", "a") == "a");
    auto const large = std::string(std::size_t { 1 } << 20, 'a');
    CHECK(natives::replace("a", large, large) == std::nullopt);
}

TEST_CASE("natives.Text.lists")
{
    CHECK(natives::split(",", ",a,,b") == Texts { "", "a", "", "b" });
    CHECK(natives::split(",", "") == Texts { "" });
    CHECK(natives::split("aa", "aaa") == Texts { "", "a" });
    CHECK(natives::split("", "ae\u0301") == Texts { "a", "e\u0301" });
    CHECK(natives::split("", "").empty());

    CHECK(natives::lines("a\r\n\nb\rc\r\r\n") == Texts { "a", "", "b\rc\r" });
    CHECK(natives::lines("a\nb") == Texts { "a", "b" });
    CHECK(natives::lines("").empty());

    CHECK(natives::join(", ", Texts { "a", "", "b" }) == "a, , b");
    CHECK(natives::join(", ", {}) == "");
    CHECK(natives::join(std::string(std::size_t { 1 } << 20, 'a'), Texts(3000)) == std::nullopt);

    CHECK(natives::bytes("aä") == Numbers { 0x61, 0xC3, 0xA4 });
    CHECK(natives::codepoints("a\U0001F600") == Numbers { 0x61, 0x1F600 });
    // A family of three, joined, and a flag.
    CHECK(natives::graphemes("\U0001F468\u200D\U0001F469\u200D\U0001F467\U0001F1E9\U0001F1EA")
          == Texts { "\U0001F468\u200D\U0001F469\u200D\U0001F467", "\U0001F1E9\U0001F1EA" });
    CHECK(natives::graphemeLength("ae\u0301\r\n") == 3);
}

TEST_CASE("natives.Text.repeat")
{
    CHECK(natives::repeat(3, "ab") == "ababab");
    CHECK(natives::repeat(0, "ab") == "");
    CHECK(natives::repeat(-1, "ab") == "");
    CHECK(natives::repeat(std::numeric_limits<int64_t>::max(), "") == "");
    CHECK(natives::repeat(std::numeric_limits<int64_t>::max(), "ab") == std::nullopt);
}

TEST_CASE("natives.Text.parseI64")
{
    CHECK(natives::parseI64("-9223372036854775808") == std::numeric_limits<int64_t>::min());
    CHECK(natives::parseI64("007") == 7);
    CHECK(natives::parseI64("-9223372036854775809").error() == "the number does not fit in an i64");
    CHECK(natives::parseI64("9223372036854775808").error() == "the number does not fit in an i64");
    for (std::string_view const text: { "", "-", "+1", " 1", "1 ", "1.0" })
    {
        INFO(text);
        CHECK(natives::parseI64(text).error() == "not a whole number");
    }
}

TEST_CASE("natives.Text.parseF64")
{
    struct Row
    {
        std::string_view text;
        double expected = 0;
    };

    for (auto const& [text, expected]: {
             Row { .text = "12", .expected = 12.0 },
             Row { .text = "-1.5e+2", .expected = -150.0 },
             Row { .text = "25E-1", .expected = 2.5 },
             Row { .text = "inf", .expected = std::numeric_limits<double>::infinity() },
             Row { .text = "-inf", .expected = -std::numeric_limits<double>::infinity() },
             // Halfway between two floats, which goes to the even one, and just above.
             Row { .text = "9007199254740993", .expected = 9007199254740992.0 },
             Row { .text = "9007199254740993.00000000000000000001", .expected = 9007199254740994.0 },
             Row { .text = "5e-324", .expected = std::numeric_limits<double>::denorm_min() },
             Row { .text = "0.1e-400", .expected = 0.0 },
             Row { .text = "0e99999999999999999999", .expected = 0.0 },
         })
    {
        INFO(text);
        CHECK(natives::parseF64(text) == expected);
    }
    CHECK(std::isnan(natives::parseF64("nan").value()));
    CHECK(std::signbit(natives::parseF64("-1e-400").value()));

    for (std::string_view const text: { "1e309", "-1e99999999999999999999" })
    {
        INFO(text);
        CHECK(natives::parseF64(text).error() == "the number is too large for an f64");
    }
    for (std::string_view const text:
         { "", "-", "+1", " 1", "1 ", "1.", ".5", "1e", "1e+", "-nan", "0x10", "infinity" })
    {
        INFO(text);
        CHECK(natives::parseF64(text).error() == "not a number");
    }
}

TEST_CASE("natives.Text.formatNumber")
{
    CHECK(natives::formatNumber(",", 1234567) == "1,234,567");
    CHECK(natives::formatNumber("", 1234) == "1234");
    CHECK(natives::formatNumber("·_", -123456) == "-123·_456");
    CHECK(natives::formatNumber(",", 0) == "0");
    CHECK(natives::formatNumber(",", std::numeric_limits<int64_t>::min()) == "-9,223,372,036,854,775,808");
}

TEST_CASE("natives.Text.charRange")
{
    CHECK(natives::charRange("a", "c") == Texts { "a", "b", "c" });
    CHECK(natives::charRange("b", "a").empty());
    CHECK(natives::charRange("", "a").empty());
    CHECK(natives::charRange("a", "bc").empty());
    CHECK(natives::charRange("\uD7FF", "\uE000") == Texts { "\uD7FF", "\uE000" });
}

TEST_CASE("natives.Text.permissions")
{
    CHECK(natives::formatMode(0b111'101'101) == "rwxr-xr-x");
    CHECK(natives::formatMode(0b1'000'010'000'001) == "-w------x");

    CHECK(natives::isReadable(0b000'000'100));
    CHECK_FALSE(natives::isReadable(0b1'011'011'011));
    CHECK(natives::isWritable(0b000'010'000));
    CHECK_FALSE(natives::isWritable(0b1'101'101'101));
    CHECK(natives::isExecutable(0b001'000'000));
    CHECK_FALSE(natives::isExecutable(0b1'110'110'110));
}
