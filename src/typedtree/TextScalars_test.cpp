// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <clocale>
#include <cmath>
#include <limits>
#include <string>
#include <string_view>

#include <typedtree/TextScalars.hpp>

using namespace endo::typedtree::text;

namespace
{

/// A float and how it is written.
struct FloatCase
{
    double value {};
    FloatWidth width;
    std::string_view text;
};

/// The largest `f32`, and the smallest ones of both sizes, which need the fewest digits.
constexpr auto LargestF32 = static_cast<double>(std::numeric_limits<float>::max());
constexpr auto SmallestF32 = static_cast<double>(std::numeric_limits<float>::denorm_min());
constexpr auto SmallestF64 = std::numeric_limits<double>::denorm_min();

/// Selects a locale for numbers and restores the one before at the end.
class NumericLocale
{
  public:
    explicit NumericLocale(char const* name): _isSet { std::setlocale(LC_NUMERIC, name) != nullptr } {}

    ~NumericLocale() { std::setlocale(LC_NUMERIC, _before.c_str()); }

    NumericLocale(NumericLocale const&) = delete;
    NumericLocale& operator=(NumericLocale const&) = delete;

    [[nodiscard]] bool isSet() const { return _isSet; }

  private:
    std::string _before = std::setlocale(LC_NUMERIC, nullptr);
    bool _isSet;
};

} // namespace

TEST_CASE("TextScalars.floats")
{
    // The bounds between plain and scientific notation are those of "Printing" in the document.
    auto const tested = GENERATE(values<FloatCase>({
        { .value = 0.0, .width = FloatWidth::F64, .text = "0.0" },
        { .value = -0.0, .width = FloatWidth::F64, .text = "-0.0" },
        { .value = 1.0, .width = FloatWidth::F64, .text = "1.0" },
        { .value = -1.5, .width = FloatWidth::F64, .text = "-1.5" },
        { .value = 100.0, .width = FloatWidth::F64, .text = "100.0" },
        { .value = 123.456, .width = FloatWidth::F64, .text = "123.456" },
        { .value = 0.1, .width = FloatWidth::F64, .text = "0.1" },
        { .value = 0.0001, .width = FloatWidth::F64, .text = "0.0001" },
        { .value = 0.00012345, .width = FloatWidth::F64, .text = "0.00012345" },
        { .value = 0.00001, .width = FloatWidth::F64, .text = "1e-5" },
        { .value = 1.5e-7, .width = FloatWidth::F64, .text = "1.5e-7" },
        { .value = 1e15, .width = FloatWidth::F64, .text = "1000000000000000.0" },
        { .value = 1234567890123456.0, .width = FloatWidth::F64, .text = "1234567890123456.0" },
        { .value = 1e16, .width = FloatWidth::F64, .text = "1e16" },
        { .value = 12345678901234567890.0, .width = FloatWidth::F64, .text = "1.2345678901234567e19" },
        // 2^70, whose exact decimal digits are more than are needed
        { .value = 1180591620717411303424.0, .width = FloatWidth::F64, .text = "1.1805916207174113e21" },
        { .value = 0.1 + 0.2, .width = FloatWidth::F64, .text = "0.30000000000000004" },
        { .value = 1.7976931348623157e308, .width = FloatWidth::F64, .text = "1.7976931348623157e308" },
        { .value = SmallestF64, .width = FloatWidth::F64, .text = "5e-324" },
        { .value = static_cast<double>(0.1F), .width = FloatWidth::F32, .text = "0.1" },
        { .value = static_cast<double>(0.1F), .width = FloatWidth::F64, .text = "0.10000000149011612" },
        { .value = LargestF32, .width = FloatWidth::F32, .text = "3.4028235e38" },
        { .value = SmallestF32, .width = FloatWidth::F32, .text = "1e-45" },
        { .value = std::numeric_limits<double>::infinity(), .width = FloatWidth::F64, .text = "inf" },
        { .value = -std::numeric_limits<double>::infinity(), .width = FloatWidth::F32, .text = "-inf" },
    }));
    INFO(tested.text);
    CHECK(formatFloat(tested.value, tested.width) == tested.text);
    auto const read = parseFloat(tested.text, tested.width);
    REQUIRE(read);
    CHECK(*read == tested.value);
    CHECK(std::signbit(*read) == std::signbit(tested.value));
}

TEST_CASE("TextScalars.not_a_number")
{
    CHECK(formatFloat(std::numeric_limits<double>::quiet_NaN(), FloatWidth::F64) == "nan");
    CHECK(formatFloat(-std::numeric_limits<double>::quiet_NaN(), FloatWidth::F32) == "nan");
    auto const read = parseFloat("nan", FloatWidth::F64);
    REQUIRE(read);
    CHECK(std::isnan(*read));
}

TEST_CASE("TextScalars.floats_with_more_digits_than_needed")
{
    CHECK(parseFloat("0.10000000000000000000000000000000000000000000000000000000000001", FloatWidth::F64)
          == 0.1);
    CHECK(parseFloat("1.0e2", FloatWidth::F64) == 100.0);
    CHECK(parseFloat("0.0e999", FloatWidth::F64) == 0.0);
    // Just above the middle of 1 and the next f32. Rounded to f64 first, it would be the middle exactly and
    // then become 1.
    CHECK(parseFloat("1.00000005960464477540", FloatWidth::F32)
          == static_cast<double>(std::nextafter(1.0F, 2.0F)));
}

TEST_CASE("TextScalars.malformed_floats")
{
    auto const text = GENERATE(values<std::string_view>(
        { "",         "1",    "-1",    "1.",     ".5",    "-.5",  "+1.0",  "1.0e", "1e+5",
          "1E5",      "01.0", "1.0.0", "1.0e5.", "1e5e5", "-",    "-nan",  "nan1", "0x1.8",
          "infinity", " 1.0", "1.0 ",  "1,5",    "1.0f",  "1.-5", "--1.0", "e5",   "1.0e--5" }));
    INFO(text);
    CHECK(parseFloat(text, FloatWidth::F64) == std::unexpected { FloatError::Malformed });
}

TEST_CASE("TextScalars.floats_out_of_range")
{
    CHECK(parseFloat("1e309", FloatWidth::F64) == std::unexpected { FloatError::OutOfRange });
    CHECK(parseFloat("-1e309", FloatWidth::F64) == std::unexpected { FloatError::OutOfRange });
    CHECK(parseFloat("1e-400", FloatWidth::F64) == std::unexpected { FloatError::OutOfRange });
    CHECK(parseFloat("1e39", FloatWidth::F32) == std::unexpected { FloatError::OutOfRange });
    CHECK(parseFloat("1e-46", FloatWidth::F32) == std::unexpected { FloatError::OutOfRange });
}

TEST_CASE("TextScalars.floats_do_not_depend_on_the_locale")
{
    for (auto const* const name: { "de_DE.UTF-8", "de_DE.utf8", "de-DE", "fr_FR.UTF-8", "fr_FR.utf8" })
    {
        auto const locale = NumericLocale { name };
        if (!locale.isSet() || std::string_view { std::localeconv()->decimal_point } != ",")
            continue;
        CHECK(formatFloat(1234.5, FloatWidth::F64) == "1234.5");
        CHECK(parseFloat("1234.5", FloatWidth::F64) == 1234.5);
        CHECK(parseFloat("1234.5", FloatWidth::F32) == 1234.5);
        CHECK(parseFloat("1234,5", FloatWidth::F64) == std::unexpected { FloatError::Malformed });
        return;
    }
    SKIP("no locale with a decimal comma is installed");
}

TEST_CASE("TextScalars.utf8")
{
    struct Case
    {
        char32_t character;
        std::string_view bytes;
    };

    auto const tested = GENERATE(values<Case>({
        { .character = U'a', .bytes = "a" },
        { .character = U'\x7F', .bytes = "\x7F" },
        { .character = U'\u0080', .bytes = "\xC2\x80" },
        { .character = U'\u07FF', .bytes = "\xDF\xBF" },
        { .character = U'\u0800', .bytes = "\xE0\xA0\x80" },
        { .character = U'\uD7FF', .bytes = "\xED\x9F\xBF" },
        { .character = U'\uFFFF', .bytes = "\xEF\xBF\xBF" },
        { .character = U'\U00010000', .bytes = "\xF0\x90\x80\x80" },
        { .character = U'\U0010FFFF', .bytes = "\xF4\x8F\xBF\xBF" },
    }));
    CHECK(encodeUtf8(tested.character) == tested.bytes);
    auto const followed = std::string { tested.bytes } + "x";
    auto const decoded = decodeUtf8(followed);
    REQUIRE(decoded);
    CHECK(decoded->character == tested.character);
    CHECK(decoded->length == tested.bytes.size());
}

TEST_CASE("TextScalars.invalid_utf8")
{
    auto const bytes = GENERATE(values<std::string_view>({
        "\x80",             // a continuation without a start
        "\xC3",             // nothing follows
        "\xC3x",            // something else follows
        "\xE2\x82",         // too short
        "\xC0\x80",         // more bytes than needed
        "\xE0\x9F\xBF",     // more bytes than needed
        "\xF0\x8F\xBF\xBF", // more bytes than needed
        "\xED\xA0\x80",     // a surrogate
        "\xF4\x90\x80\x80", // too large
        "\xFF",
    }));
    CHECK_FALSE(decodeUtf8(bytes));
}

TEST_CASE("TextScalars.quote")
{
    CHECK(quote("") == R"("")");
    CHECK(quote("plain 'text' /") == R"("plain 'text' /")");
    CHECK(quote("\"\\\n\t\r") == R"("\"\\\n\t\r")");
    CHECK(quote(std::string_view { "\0\x01\x1F\x7F", 4 }) == R"("\u{0}\u{1}\u{1f}\u{7f}")");
    CHECK(quote("\u0080\u009F\u00A0ü\u20AC\U0001F600") == "\"\\u{80}\\u{9f}\u00A0ü\u20AC\U0001F600\"");
}
