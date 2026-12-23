// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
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
