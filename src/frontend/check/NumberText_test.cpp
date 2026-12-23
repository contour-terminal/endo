// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <string_view>

#include <frontend/check/NumberText.hpp>

using namespace endo::frontend;
using endo::typedtree::Primitive;

namespace
{

struct FitSample
{
    std::string_view text;
    Primitive type;
    bool isFitting;
};

constexpr auto FitSamples = std::to_array<FitSample>({
    { .text = "255", .type = Primitive::U8, .isFitting = true },
    { .text = "256", .type = Primitive::U8, .isFitting = false },
    { .text = "-1", .type = Primitive::U8, .isFitting = false },
    { .text = "-0", .type = Primitive::U8, .isFitting = true },
    { .text = "127", .type = Primitive::I8, .isFitting = true },
    { .text = "128", .type = Primitive::I8, .isFitting = false },
    { .text = "-128", .type = Primitive::I8, .isFitting = true },
    { .text = "-129", .type = Primitive::I8, .isFitting = false },
    { .text = "0xFF", .type = Primitive::U8, .isFitting = true },
    { .text = "0XFF", .type = Primitive::I8, .isFitting = false },
    { .text = "-0x80", .type = Primitive::I8, .isFitting = true },
    { .text = "0o377", .type = Primitive::U8, .isFitting = true },
    { .text = "0b100000000", .type = Primitive::U8, .isFitting = false },
    { .text = "9223372036854775807", .type = Primitive::I64, .isFitting = true },
    { .text = "9223372036854775808", .type = Primitive::I64, .isFitting = false },
    { .text = "-9223372036854775808", .type = Primitive::I64, .isFitting = true },
    { .text = "-9223372036854775809", .type = Primitive::I64, .isFitting = false },
    { .text = "18446744073709551615", .type = Primitive::U64, .isFitting = true },
    { .text = "18446744073709551616", .type = Primitive::U64, .isFitting = false },
    { .text = "99999999999999999999999999", .type = Primitive::BigInt, .isFitting = true },
    { .text = "1e308", .type = Primitive::F64, .isFitting = true },
    { .text = "1e309", .type = Primitive::F64, .isFitting = false },
    { .text = "1e38", .type = Primitive::F32, .isFitting = true },
    { .text = "1e39", .type = Primitive::F32, .isFitting = false },
});

} // namespace

TEST_CASE("NumberText: a number fits in a type")
{
    for (auto const& sample: FitSamples)
    {
        CAPTURE(sample.text, primitiveInfo(sample.type).name);
        CHECK(fits(sample.text, sample.type) == sample.isFitting);
    }
}

TEST_CASE("NumberText: a number with a unit fits in 64 bits")
{
    CHECK(fits("5", syntax::Unit::Megabytes));
    CHECK(fits("1.5", syntax::Unit::Hours));
    CHECK(fits("8388607", syntax::Unit::Terabytes));
    CHECK_FALSE(fits("8388608", syntax::Unit::Terabytes));
    CHECK(fits("-8388608", syntax::Unit::Terabytes));
    CHECK_FALSE(fits("8388608.5", syntax::Unit::Terabytes));
    CHECK_FALSE(fits("99999999999999999999", syntax::Unit::Bytes));
}

TEST_CASE("NumberText: the form of a number")
{
    CHECK(formOf("42") == NumberForm::Whole);
    CHECK(formOf("-0x1E") == NumberForm::Whole);
    CHECK(formOf("1.5") == NumberForm::Fraction);
    CHECK(formOf("1e9") == NumberForm::Fraction);
}

TEST_CASE("NumberText: the value of a number")
{
    CHECK(decimalOf("007") == "7");
    CHECK(decimalOf("-0") == "0");
    CHECK(decimalOf("0x0") == "0");
    CHECK(decimalOf("-0xFF") == "-255");
    CHECK(decimalOf("0xFFFFFFFFFFFFFFFFFFFF") == "1208925819614629174706175");
    CHECK(decimalOf("0b101") == "5");
    CHECK(decimalOf("0x3B9ACA00") == "1000000000");
    // One digit more than what is added at once
    CHECK(decimalOf("0x100000000") == "4294967296");
    CHECK(decimalOf("0o77777777777") == "8589934591");
    CHECK(decimalOf("0b111111111111111111111111111111111") == "8589934591");
    CHECK(decimalOf("0x00000000000000000001") == "1");
    CHECK(floatOf("0x10", endo::typedtree::Primitive::F64) == 16.0);
    CHECK(floatOf("0.1", endo::typedtree::Primitive::F32) == static_cast<double>(0.1F));
    CHECK(amountOf("5", syntax::Unit::Megabytes) == 5'242'880);
    CHECK(amountOf("-8388608", syntax::Unit::Terabytes) == std::numeric_limits<int64_t>::min());
    CHECK(amountOf("4.35", syntax::Unit::Seconds) == 4350);
}
