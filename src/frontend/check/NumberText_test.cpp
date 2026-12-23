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

struct DecimalSample
{
    std::string_view text;
    std::string_view decimal;
};

/// Numbers beyond 64 bits; the decimal digits were computed with Python.
constexpr auto LargeNumbers = std::to_array<DecimalSample>({
    { .text = "0x123456789abcdef0123456789abcdef0", .decimal = "24197857203266734864793317670504947440" },
    { .text = "0o221505317046536336740110642547423257157360",
      .decimal = "24197857203266734864793317670504947440" },
    { .text = "0b1001000110100010101100111100010011010101111001101111011110000000100100011010001010110011"
              "1100010011010101111001101111011110000",
      .decimal = "24197857203266734864793317670504947440" },
    { .text = "0xffffffffffffffff", .decimal = "18446744073709551615" },
    { .text = "0o1777777777777777777777", .decimal = "18446744073709551615" },
    { .text = "0b1111111111111111111111111111111111111111111111111111111111111111",
      .decimal = "18446744073709551615" },
    { .text = "0x10000000000000000", .decimal = "18446744073709551616" },
    { .text = "0o2000000000000000000000", .decimal = "18446744073709551616" },
    { .text = "0b10000000000000000000000000000000000000000000000000000000000000000",
      .decimal = "18446744073709551616" },
    { .text = "0x10000000000000001", .decimal = "18446744073709551617" },
    { .text = "0o2000000000000000000001", .decimal = "18446744073709551617" },
    { .text = "0b10000000000000000000000000000000000000000000000000000000000000001",
      .decimal = "18446744073709551617" },
    { .text = "0xffffffffffffffffffffffff", .decimal = "79228162514264337593543950335" },
    { .text = "0o77777777777777777777777777777777", .decimal = "79228162514264337593543950335" },
    { .text = "0b1111111111111111111111111111111111111111111111111111111111111111111111111111111111111111"
              "11111111",
      .decimal = "79228162514264337593543950335" },
    { .text = "0x1000000000000000000000000", .decimal = "79228162514264337593543950336" },
    { .text = "0o100000000000000000000000000000000", .decimal = "79228162514264337593543950336" },
    { .text = "0b1000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
              "000000000",
      .decimal = "79228162514264337593543950336" },
    { .text = "0x1000000000000000000000001", .decimal = "79228162514264337593543950337" },
    { .text = "0o100000000000000000000000000000001", .decimal = "79228162514264337593543950337" },
    { .text = "0b1000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
              "000000001",
      .decimal = "79228162514264337593543950337" },
    { .text = "0xffffffffffffffffffffffffffffffff", .decimal = "340282366920938463463374607431768211455" },
    { .text = "0o3777777777777777777777777777777777777777777",
      .decimal = "340282366920938463463374607431768211455" },
    { .text = "0b1111111111111111111111111111111111111111111111111111111111111111111111111111111111111111"
              "1111111111111111111111111111111111111111",
      .decimal = "340282366920938463463374607431768211455" },
    { .text = "0x100000000000000000000000000000000", .decimal = "340282366920938463463374607431768211456" },
    { .text = "0o4000000000000000000000000000000000000000000",
      .decimal = "340282366920938463463374607431768211456" },
    { .text = "0b1000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
              "00000000000000000000000000000000000000000",
      .decimal = "340282366920938463463374607431768211456" },
    { .text = "0x100000000000000000000000000000001", .decimal = "340282366920938463463374607431768211457" },
    { .text = "0o4000000000000000000000000000000000000000001",
      .decimal = "340282366920938463463374607431768211457" },
    { .text = "0b1000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
              "00000000000000000000000000000000000000001",
      .decimal = "340282366920938463463374607431768211457" },
    { .text = "0xfffffffffffffffffffffffffffffffff", .decimal = "5444517870735015415413993718908291383295" },
    { .text = "-0x33b2e3c9fd0803ce8000000", .decimal = "-1000000000000000000000000000" },
    { .text = "0x8d4fd3553bac3577dd3e88816e8da12f40a50d80ac655bd202b7a697fa43b3c78dab80ff533398dd6e319a76"
              "d0f5c5522a5569dfa4c6f8fd7b9404f2cb070a469cb9ba334064bd9848713bff2bd9f50667869067634db982c6"
              "e31a59636701913c42ff6a8eebad88cbd9838a79851d7f658cff6070f64675afa6000a20688dc99b60f6e99275"
              "24cff21da4541e8d81b492b39d3fc3b01152869399bfdf697148164e39a44d7d0849bbefaf2ff6b0d31a976be2"
              "67e2b1664b057fa04e0fefaa74bcadd8461ab1e75b4143bfe2a075d172bf48ea464b94da8acca119646b89000f"
              "a55856475be95f399369ae533665f28af861a72e757f9d4b07f30b6900b3edbd77efa526a03ab08e137c92cd7e"
              "053827df29b22dbee2ee8da512b7e4fc8dfe9d18cd8204059a126a83f5ef6ef591130ffc4503c14ed873066c42"
              "5d6caee00e0f409cf15f2d82b3ebbba3e345b6ddff451309bff7c061745157be84104a542d27a215c0fe081e69"
              "4a88a452de83fd2ea6dd14690d84e809d9ed91bde7f252bc7a7dfde3b3d87d0bb0137862140a13b2a28205a539"
              "4cbe4280a56969f90ba48bf0573c9d58f8b40753b5379f4b070da4af8361be0b461ea118a696317b8d923378f9"
              "41e9692ad0b9a71e1c947119f7e6201a6f133cc9cfd599bb4696198e6b710a1182c27faa17f04c81f9b7158ca0"
              "1e94aaecf795",
      .decimal = "727647724651945413273477081861609869585971154619350763769128416922172858933248050191636956"
                 "338430076916175974632087805195167522410386604852295486064188596318077031299565401575988427"
                 "833591882369988811401401040156460950583208264804781109644119978886835099305465404694635604"
                 "832217824071373228157858598788782981853203929256864967887564224609965084464413161495036190"
                 "423313917332996026928732702286015507189307678959905715730286606929179450205873436025599307"
                 "194035833298228727955850133596280237493989345331102969747092775451598241041515258601098211"
                 "998614208134870685046093251097045745346554628142022618092269081647644650044494658619155789"
                 "745149707836304069003658027001007110041904762498749530627276723488896959232120745210075806"
                 "843267353558457206964282943320945635952344562020017589100640697103494885659123040435275555"
                 "688181584974832529321800151390189201337900179413826891218469049281694306674419823926700540"
                 "441577203373537154970750551296836129893582727311764711053421284623584842814554511042529583"
                 "560428829707866390074073088199801318321931131369640194564763828561727092123011683445089156"
                 "268418773426151581466471549121288504303847207510381810991231802513112285021088549275803585"
                 "3656281993238387037303867532179349" },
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

TEST_CASE("NumberText: the value of a number beyond 64 bits")
{
    for (auto const& sample: LargeNumbers)
    {
        CAPTURE(sample.text);
        CHECK(decimalOf(sample.text) == sample.decimal);
    }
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
