// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <runtime/Bigint.hpp>

using namespace endo::runtime::bigint;

namespace
{

/// The operations on numbers for which nobody would want to stop them.
auto const Never = StopQuestion {};

std::expected<Bigint, Error> multiply(BigintView left, BigintView right)
{
    return multiply(left, right, Never);
}

std::expected<Division, Error> divideWithRemainder(BigintView dividend, BigintView divisor)
{
    return divideWithRemainder(dividend, divisor, Never);
}

std::expected<Bigint, Error> divide(BigintView dividend, BigintView divisor)
{
    return divide(dividend, divisor, Never);
}

std::expected<Bigint, Error> remainder(BigintView dividend, BigintView divisor)
{
    return remainder(dividend, divisor, Never);
}

std::expected<Bigint, Error> power(BigintView base, BigintView exponent)
{
    return power(base, exponent, Never);
}

std::expected<Bigint, Error> power(BigintView base, int64_t exponent)
{
    return power(base, exponent, Never);
}

std::expected<std::string, Error> toText(BigintView value)
{
    return toText(value, Never);
}

std::expected<Bigint, Error> fromText(std::string_view text)
{
    return fromText(text, Never);
}

/// The value that @p text spells.
Bigint big(std::string_view text)
{
    return fromText(text).value();
}

/// The decimal text of @p value.
std::string text(Bigint const& value)
{
    return toText(value).value();
}

/// The decimal text of @p result, or the name of its error.
std::string text(std::expected<Bigint, Error> const& result)
{
    if (result)
        return text(*result);
    switch (result.error())
    {
        case Error::DivisionByZero: return "DivisionByZero";
        case Error::NegativeExponent: return "NegativeExponent";
        case Error::TooLarge: return "TooLarge";
        case Error::Malformed: return "Malformed";
        case Error::Stopped: return "Stopped";
    }
    return "";
}

/// The value with these digits, least significant first.
Bigint ofDigits(std::vector<uint32_t> digits, Sign sign = Sign::NonNegative)
{
    return Bigint { std::move(digits), sign };
}

/// 2 to the power of @p exponent.
Bigint powerOfTwo(int64_t exponent)
{
    return power(fromInteger(int32_t { 2 }), exponent).value();
}

/// @p count times the character @p digit.
std::string repeated(std::size_t count, char digit)
{
    return std::string(count, digit);
}

/// The first estimate of a quotient digit in Knuth's algorithm D (The Art of Computer Programming, volume 2,
/// 4.3.1, step D3), after its refinement. It is computed here apart from the code under test, to show which
/// operands reach the correction in step D6: those where it is still too large.
/// @param dividend One digit longer than the divisor.
/// @param divisor At least two digits, with the highest bit set.
uint64_t estimatedDigit(std::span<uint32_t const> dividend, std::span<uint32_t const> divisor)
{
    auto const base = uint64_t { 1 } << 32;
    auto const length = divisor.size();
    auto const numerator = (uint64_t { dividend[length] } << 32) | dividend[length - 1];
    auto estimate = numerator / divisor[length - 1];
    auto rest = numerator % divisor[length - 1];
    while (rest < base
           && (estimate >= base || estimate * divisor[length - 2] > ((rest << 32) | dividend[length - 2])))
    {
        --estimate;
        rest += divisor[length - 1];
    }
    return estimate;
}

/// Numbers that are the same on every run and with every standard library.
class Numbers
{
  public:
    /// 64 bits (the generator SplitMix64).
    uint64_t bits()
    {
        _state += 0x9E37'79B9'7F4A'7C15;
        auto mixed = _state;
        mixed = (mixed ^ (mixed >> 30)) * 0xBF58'476D'1CE4'E5B9;
        mixed = (mixed ^ (mixed >> 27)) * 0x94D0'49BB'1331'11EB;
        return mixed ^ (mixed >> 31);
    }

    /// A digit, often one of those where carries and corrections happen.
    uint32_t digit()
    {
        constexpr auto Special = std::array<uint32_t, 5> { 0, 1, 0x7FFF'FFFF, 0x8000'0000, 0xFFFF'FFFF };
        auto const choice = bits() % (2 * Special.size());
        return choice < Special.size() ? std::span { Special }[choice] : static_cast<uint32_t>(bits() >> 32);
    }

    /// A number of up to @p maxDigits digits.
    Bigint next(std::size_t maxDigits)
    {
        auto digits = std::vector<uint32_t>(bits() % (maxDigits + 1));
        std::ranges::generate(digits, [this] { return digit(); });
        return ofDigits(std::move(digits), bits() % 2 == 0 ? Sign::NonNegative : Sign::Negative);
    }

  private:
    uint64_t _state = 20'261'223;
};

/// Checks that every value of @p T at its limits converts to a bigint and back, and that the values next to
/// them do not fit.
template <FixedInteger T>
void checkLimits(std::string_view least, std::string_view greatest)
{
    using Limits = std::numeric_limits<T>;
    CHECK(text(fromInteger(Limits::min())) == least);
    CHECK(text(fromInteger(Limits::max())) == greatest);
    CHECK(toInteger<T>(big(least)) == Limits::min());
    CHECK(toInteger<T>(big(greatest)) == Limits::max());
    CHECK(toInteger<T>(Bigint {}) == T { 0 });

    auto const one = fromInteger(int32_t { 1 });
    CHECK(toInteger<T>(subtract(big(least), one)) == std::nullopt);
    CHECK(toInteger<T>(add(big(greatest), one)) == std::nullopt);
    CHECK(toInteger<T>(powerOfTwo(64)) == std::nullopt);
    CHECK(toInteger<T>(negate(powerOfTwo(64))) == std::nullopt);
    CHECK(toInteger<T>(powerOfTwo(200)) == std::nullopt);
}

} // namespace

TEST_CASE("Bigint.zero_and_leading_zeros")
{
    CHECK(Bigint {}.digits().empty());
    CHECK(ofDigits({ 0, 0 }, Sign::Negative) == Bigint {});
    CHECK(ofDigits({ 7, 0, 0 }, Sign::Negative).digits().size() == 1);

    auto const digits = std::vector<uint32_t> { 5, 0, 0 };
    auto const view = BigintView { digits, Sign::Negative };
    CHECK(view.digits().size() == 1);
    CHECK(view.isNegative());
    auto const zero = BigintView { std::span { digits }.last(2), Sign::Negative };
    CHECK(zero.isZero());
    CHECK_FALSE(zero.isNegative());
    CHECK(compare(zero, Bigint {}) == std::strong_ordering::equal);
}

TEST_CASE("Bigint.text")
{
    for (auto const* const same: { "0",
                                   "7",
                                   "-7",
                                   "999999999",
                                   "1000000000",
                                   "1000000001",
                                   "-1000000000000000000",
                                   "2147483647",
                                   "2147483648",
                                   "4294967295",
                                   "4294967296",
                                   "9223372036854775807",
                                   "-9223372036854775808",
                                   "18446744073709551615",
                                   "18446744073709551616",
                                   "340282366920938463463374607431768211456" })
        CHECK(text(big(same)) == same);

    CHECK(big("4294967296") == ofDigits({ 0, 1 }));
    CHECK(big("18446744073709551616") == ofDigits({ 0, 0, 1 }));
    CHECK(text(big("-0")) == "0");
    CHECK(text(big("0000000000000000000000012")) == "12");
    CHECK(text(big("-000000000000000000")) == "0");
}

TEST_CASE("Bigint.malformed_text")
{
    for (auto const* const malformed: { "",
                                        "-",
                                        "+1",
                                        "--1",
                                        " 1",
                                        "1 ",
                                        "1_000",
                                        "0x10",
                                        "1.0",
                                        "1e3",
                                        "12345678901a",
                                        "a12345678901",
                                        "1-" })
    {
        CAPTURE(malformed);
        CHECK(text(fromText(malformed)) == "Malformed");
    }
}

TEST_CASE("Bigint.text_of_1000_digits")
{
    auto const nines = repeated(1000, '9');
    CHECK(text(big(nines)) == nines);
    CHECK(text(big("-" + nines)) == "-" + nines);
    CHECK(text(add(big(nines), fromInteger(int32_t { 1 }))) == "1" + repeated(1000, '0'));
    CHECK(power(big("10"), 999).value() == big("1" + repeated(999, '0')));

    auto mixed = std::string {};
    for (auto const i: std::views::iota(1, 1001))
        mixed += static_cast<char>('0' + (i * i % 10));
    CHECK(text(big(mixed)) == mixed);
}

TEST_CASE("Bigint.known_results")
{
    // Computed with Python.
    auto const a = big("813141374648144740123293884309001699836293699751474612711447876299578472341");
    auto const b = big("1174636374794137318322466476278800331640");
    CHECK(text(add(a, b)) == "813141374648144740123293884309001701010930074545611931033914352578378803981");
    CHECK(text(subtract(a, b))
          == "813141374648144740123293884309001698661657324957337294388981400020778140701");
    CHECK(
        text(multiply(a, b))
        == "9551454365118181740457199325977079060740959444831235806681156296018378302241136532204201392361619"
           "14396875367169240");
    CHECK(text(divide(a, b)) == "692249441696927754838852853429122947");
    CHECK(text(remainder(a, b)) == "1100983591582611883928423315441644329261");
    CHECK(text(power(big("3"), 100)) == "515377520732011331036461129765621272702107522001");
    CHECK(text(power(big("-7"), 33)) == "-7730993719707444524137094407");
    CHECK(text(power(big("7"), 80))
          == "40536215597144386832065866109016673800875222251012083746192454448001");
}

TEST_CASE("Bigint.add_and_subtract_signs")
{
    struct Row
    {
        std::string_view left;
        std::string_view right;
        std::string_view sum;
        std::string_view difference;
    };

    for (auto const& row: {
             Row { .left = "5", .right = "3", .sum = "8", .difference = "2" },
             Row { .left = "5", .right = "-3", .sum = "2", .difference = "8" },
             Row { .left = "-5", .right = "3", .sum = "-2", .difference = "-8" },
             Row { .left = "-5", .right = "-3", .sum = "-8", .difference = "-2" },
             Row { .left = "3", .right = "5", .sum = "8", .difference = "-2" },
             Row { .left = "3", .right = "-5", .sum = "-2", .difference = "8" },
             Row { .left = "-3", .right = "5", .sum = "2", .difference = "-8" },
             Row { .left = "-3", .right = "-5", .sum = "-8", .difference = "2" },
             Row { .left = "5", .right = "5", .sum = "10", .difference = "0" },
             Row { .left = "-5", .right = "5", .sum = "0", .difference = "-10" },
             Row { .left = "0", .right = "-5", .sum = "-5", .difference = "5" },
             Row { .left = "-5", .right = "0", .sum = "-5", .difference = "-5" },
             Row { .left = "0", .right = "0", .sum = "0", .difference = "0" },
             Row { .left = "2147483647", .right = "1", .sum = "2147483648", .difference = "2147483646" },
             Row { .left = "9223372036854775807",
                   .right = "-1",
                   .sum = "9223372036854775806",
                   .difference = "9223372036854775808" },
             Row { .left = "18446744073709551615",
                   .right = "1",
                   .sum = "18446744073709551616",
                   .difference = "18446744073709551614" },
         })
    {
        CAPTURE(row.left, row.right);
        CHECK(text(add(big(row.left), big(row.right))) == row.sum);
        CHECK(text(subtract(big(row.left), big(row.right))) == row.difference);
    }
    CHECK(text(negate(big("5"))) == "-5");
    CHECK(text(negate(big("-5"))) == "5");
    CHECK(negate(Bigint {}) == Bigint {});
}

TEST_CASE("Bigint.carries_through_many_digits")
{
    auto const one = fromInteger(int32_t { 1 });
    auto const allOnes = ofDigits(std::vector<uint32_t>(100, 0xFFFF'FFFF));
    auto expected = std::vector<uint32_t>(101);
    expected.back() = 1;
    CHECK(add(allOnes, one) == ofDigits(expected));
    CHECK(add(one, allOnes) == ofDigits(expected));
    CHECK(subtract(ofDigits(expected), one) == allOnes);
    CHECK(subtract(one, ofDigits(expected)) == negate(allOnes));

    // (b^100 - 1)^2 == b^200 - 2 b^100 + 1
    auto square = std::vector<uint32_t>(200, 0xFFFF'FFFF);
    std::ranges::fill(std::span { square }.first(100), 0);
    square[0] = 1;
    square[100] = 0xFFFF'FFFE;
    CHECK(multiply(allOnes, allOnes) == ofDigits(square));
}

TEST_CASE("Bigint.multiply")
{
    CHECK(text(multiply(big("6"), big("7"))) == "42");
    CHECK(text(multiply(big("-6"), big("7"))) == "-42");
    CHECK(text(multiply(big("6"), big("-7"))) == "-42");
    CHECK(text(multiply(big("-6"), big("-7"))) == "42");
    CHECK(text(multiply(big("0"), big("-7"))) == "0");
    CHECK(text(multiply(big("-7"), big("0"))) == "0");
    CHECK(text(multiply(big("4294967296"), big("4294967296"))) == "18446744073709551616");
    CHECK(text(multiply(big("18446744073709551615"), big("18446744073709551615")))
          == "340282366920938463426481119284349108225");

    // (10^1000 - 1)^2
    auto const nines = big(repeated(1000, '9'));
    CHECK(text(multiply(nines, nines)) == repeated(999, '9') + "8" + repeated(999, '0') + "1");
}

TEST_CASE("Bigint.divide_signs")
{
    struct Row
    {
        std::string_view dividend;
        std::string_view divisor;
        std::string_view quotient;
        std::string_view remainder;
    };

    for (auto const& row: {
             Row { .dividend = "7", .divisor = "2", .quotient = "3", .remainder = "1" },
             Row { .dividend = "-7", .divisor = "2", .quotient = "-3", .remainder = "-1" },
             Row { .dividend = "7", .divisor = "-2", .quotient = "-3", .remainder = "1" },
             Row { .dividend = "-7", .divisor = "-2", .quotient = "3", .remainder = "-1" },
             Row { .dividend = "-6", .divisor = "2", .quotient = "-3", .remainder = "0" },
             Row { .dividend = "1", .divisor = "-2", .quotient = "0", .remainder = "1" },
             Row { .dividend = "-1", .divisor = "2", .quotient = "0", .remainder = "-1" },
             Row { .dividend = "0", .divisor = "-2", .quotient = "0", .remainder = "0" },
             Row { .dividend = "-9223372036854775808",
                   .divisor = "-1",
                   .quotient = "9223372036854775808",
                   .remainder = "0" },
             Row { .dividend = "100000000000000000000",
                   .divisor = "18446744073709551616",
                   .quotient = "5",
                   .remainder = "7766279631452241920" },
             Row { .dividend = "-100000000000000000000",
                   .divisor = "18446744073709551616",
                   .quotient = "-5",
                   .remainder = "-7766279631452241920" },
             Row { .dividend = "100000000000000000000",
                   .divisor = "-18446744073709551616",
                   .quotient = "-5",
                   .remainder = "7766279631452241920" },
             Row { .dividend = "-100000000000000000000",
                   .divisor = "-18446744073709551616",
                   .quotient = "5",
                   .remainder = "-7766279631452241920" },
         })
    {
        CAPTURE(row.dividend, row.divisor);
        CHECK(text(divide(big(row.dividend), big(row.divisor))) == row.quotient);
        CHECK(text(remainder(big(row.dividend), big(row.divisor))) == row.remainder);
    }
}

TEST_CASE("Bigint.divide_by_zero")
{
    for (auto const* const dividend: { "0", "1", "-18446744073709551616" })
    {
        CHECK(text(divide(big(dividend), Bigint {})) == "DivisionByZero");
        CHECK(text(remainder(big(dividend), Bigint {})) == "DivisionByZero");
    }
}

TEST_CASE("Bigint.divide_1000_digits")
{
    // 10^1000 - 1 == (10^500 - 1) * (10^500 + 1)
    auto const dividend = big(repeated(1000, '9'));
    auto const divisor = big(repeated(500, '9'));
    CHECK(text(divide(dividend, divisor)) == "1" + repeated(499, '0') + "1");
    CHECK(text(remainder(dividend, divisor)) == "0");
    CHECK(text(remainder(add(dividend, big("123")), negate(divisor))) == "123");
}

TEST_CASE("Bigint.divide_corrects_a_digit_that_is_too_large")
{
    struct Row
    {
        std::vector<uint32_t> dividend;
        std::vector<uint32_t> divisor;
        uint32_t quotient = 0;
    };

    // The divisors have their highest bit set, so that the division does not shift the operands first.
    for (auto const& row: {
             Row { .dividend = { 0, 0, 0x8000'0000, 0x7FFF'FFFF },
                   .divisor = { 0x0001'0000, 0, 0x8000'0000 },
                   .quotient = 0xFFFF'FFFE },
             Row { .dividend = { 0, 0, 0x8000'0000, 0 }, .divisor = { 1, 0, 0x8000'0000 }, .quotient = 0 },
         })
    {
        CAPTURE(row.quotient);
        // The estimate is too large by one, so the division reaches its correction.
        CHECK(estimatedDigit(row.dividend, row.divisor) == uint64_t { row.quotient } + 1);

        auto const dividend = ofDigits(row.dividend);
        auto const divisor = ofDigits(row.divisor);
        auto const expected = fromInteger(row.quotient);
        auto const rest = subtract(dividend, multiply(expected, divisor).value());
        CHECK(divide(dividend, divisor) == expected);
        CHECK(remainder(dividend, divisor) == rest);
        // The expected quotient is right, as 0 <= rest < divisor.
        CHECK_FALSE(rest.view().isNegative());
        CHECK(compare(rest, divisor) == std::strong_ordering::less);
    }
}

TEST_CASE("Bigint.divide_corrects_generated_numbers")
{
    auto numbers = Numbers {};
    auto corrections = 0;
    for ([[maybe_unused]] auto const round: std::views::iota(0, 2000))
    {
        auto const divisor =
            std::vector<uint32_t> { numbers.digit(), numbers.digit(), numbers.digit() | 0x8000'0000 };
        // The last digit is below the divisor's, so that the quotient has one digit.
        auto const dividend = std::vector<uint32_t> {
            numbers.digit(), numbers.digit(), numbers.digit(), numbers.digit() % divisor.back()
        };
        auto const [quotient, rest] = divideWithRemainder(ofDigits(dividend), ofDigits(divisor)).value();
        CHECK(add(multiply(quotient, ofDigits(divisor)).value(), rest) == ofDigits(dividend));
        CHECK_FALSE(rest.view().isNegative());
        CHECK(compare(rest, ofDigits(divisor)) == std::strong_ordering::less);

        auto const excess = estimatedDigit(dividend, divisor) - toInteger<uint64_t>(quotient).value();
        CHECK(excess <= 1);
        corrections += excess == 1 ? 1 : 0;
    }
    CHECK(corrections > 0);
}

TEST_CASE("Bigint.divide_identities")
{
    auto numbers = Numbers {};
    for ([[maybe_unused]] auto const round: std::views::iota(0, 3000))
    {
        auto const a = numbers.next(12);
        auto const b = numbers.next(6);
        if (b == Bigint {})
            continue;
        auto const [quotient, rest] = divideWithRemainder(a, b).value();
        CAPTURE(text(a), text(b));
        CHECK(add(multiply(quotient, b).value(), rest) == a);
        CHECK(compare(BigintView { rest.digits() }, BigintView { b.digits() }) == std::strong_ordering::less);
        CHECK((rest == Bigint {} || rest.sign() == a.sign()));
        CHECK((quotient == Bigint {} || (quotient.sign() == Sign::Negative) == (a.sign() != b.sign())));
    }
}

TEST_CASE("Bigint.other_identities")
{
    auto numbers = Numbers {};
    for ([[maybe_unused]] auto const round: std::views::iota(0, 1000))
    {
        auto const a = numbers.next(9);
        auto const b = numbers.next(9);
        auto const c = numbers.next(4);
        CAPTURE(text(a), text(b), text(c));
        CHECK(add(a, b) == add(b, a));
        CHECK(subtract(add(a, b), b) == a);
        CHECK(subtract(a, b) == negate(subtract(b, a)));
        CHECK(multiply(a, b) == multiply(b, a));
        CHECK(multiply(add(a, b), c).value() == add(multiply(a, c).value(), multiply(b, c).value()));
        CHECK(big(text(a)) == a);
        CHECK(compare(a, b) == compare(subtract(a, b), Bigint {}));
        CHECK(power(c, 3).value() == multiply(multiply(c, c).value(), c).value());
    }
}

TEST_CASE("Bigint.power")
{
    CHECK(text(power(big("0"), 0)) == "1");
    CHECK(text(power(big("-5"), 0)) == "1");
    CHECK(text(power(big("0"), 5)) == "0");
    CHECK(text(power(big("-5"), 1)) == "-5");
    CHECK(text(power(big("-5"), 2)) == "25");
    CHECK(text(power(big("-5"), 3)) == "-125");
    CHECK(text(power(big("2"), 31)) == "2147483648");
    CHECK(text(power(big("-2"), 63)) == "-9223372036854775808");
    CHECK(text(power(big("2"), 64)) == "18446744073709551616");
    CHECK(text(power(big("2"), big("64"))) == "18446744073709551616");
    CHECK(text(power(big("4294967296"), 2)) == "18446744073709551616");

    for (auto const* const base: { "0", "1", "-1", "2" })
    {
        CHECK(text(power(big(base), -1)) == "NegativeExponent");
        CHECK(text(power(big(base), std::numeric_limits<int64_t>::min())) == "NegativeExponent");
        CHECK(text(power(big(base), big("-18446744073709551616"))) == "NegativeExponent");
    }
}

TEST_CASE("Bigint.power_with_a_huge_exponent")
{
    auto const even = big("36893488147419103232");
    auto const odd = big("36893488147419103233");
    CHECK(text(power(big("0"), odd)) == "0");
    CHECK(text(power(big("1"), odd)) == "1");
    CHECK(text(power(big("-1"), odd)) == "-1");
    CHECK(text(power(big("-1"), even)) == "1");
    CHECK(text(power(big("2"), even)) == "TooLarge");
    CHECK(text(power(big("-2"), std::numeric_limits<int64_t>::max())) == "TooLarge");
}

TEST_CASE("Bigint.results_beyond_the_limit_are_refused_at_once")
{
    auto questions = 0;
    auto const count = [&questions] {
        ++questions;
        return Continuation::GoOn;
    };
    auto const maxBits = static_cast<int64_t>(MaxDigits) * 32;
    CHECK(text(power(big("2"), maxBits, count)) == "TooLarge");
    CHECK(text(power(big("3"), (maxBits * 2) / 3, count)) == "TooLarge");
    CHECK(text(power(powerOfTwo(3200), (maxBits / 3200) + 1, count)) == "TooLarge");

    auto const half = ofDigits(std::vector<uint32_t>((MaxDigits / 2) + 1, 1));
    CHECK(text(multiply(half, half, count)) == "TooLarge");
    CHECK(questions == 0);
}

TEST_CASE("Bigint.the_limit_is_exact")
{
    auto digits = std::vector<uint32_t>(MaxDigits);
    digits.back() = 0x8000'0000;
    auto const large = ofDigits(digits);
    CHECK(multiply(large, big("1")) == large);
    CHECK(text(multiply(large, big("2"))) == "TooLarge");
}

TEST_CASE("Bigint.long_operations_can_be_stopped")
{
    auto const stop = [] {
        return Continuation::Stop;
    };
    auto const large = ofDigits(std::vector<uint32_t>(4000, 0xFFFF'FFFF));
    auto const half = ofDigits(std::vector<uint32_t>(2000, 0xFFFF'FFFE));
    CHECK(text(multiply(large, large, stop)) == "Stopped");
    CHECK(text(divide(large, half, stop)) == "Stopped");
    CHECK(text(remainder(large, half, stop)) == "Stopped");
    CHECK(text(power(big("3"), 200'000, stop)) == "Stopped");
    // The largest power of two within the limit.
    CHECK(text(power(big("2"), (static_cast<int64_t>(MaxDigits) * 32) - 1, stop)) == "Stopped");
    CHECK(toText(large, stop) == std::unexpected { Error::Stopped });
    CHECK(text(fromText(repeated(40'000, '9'), stop)) == "Stopped");

    // Small operands never ask.
    CHECK(text(multiply(big("6"), big("7"), stop)) == "42");
    CHECK(text(fromText(repeated(1000, '9'), stop)) == repeated(1000, '9'));

    // An operation that is told to go on asks again.
    auto questions = 0;
    auto const count = [&questions] {
        ++questions;
        return Continuation::GoOn;
    };
    CHECK(multiply(large, large, count).has_value());
    CHECK(questions == 4000 * 4000 / static_cast<int>(StepsPerQuestion));
}

TEST_CASE("Bigint.compare")
{
    auto const ascending = std::vector<Bigint> { big("-18446744073709551617"),
                                                 big("-18446744073709551616"),
                                                 big("-4294967296"),
                                                 big("-2"),
                                                 big("-1"),
                                                 big("0"),
                                                 big("1"),
                                                 big("2147483648"),
                                                 big("4294967296"),
                                                 big("9223372036854775807"),
                                                 big("9223372036854775808"),
                                                 big("18446744073709551615"),
                                                 big("36893488147419103232"),
                                                 big("36893488147419103233") };
    for (auto const i: std::views::iota(std::size_t { 0 }, ascending.size()))
        for (auto const j: std::views::iota(std::size_t { 0 }, ascending.size()))
            CHECK(compare(ascending[i], ascending[j]) == (i <=> j));
}

TEST_CASE("Bigint.integers")
{
    checkLimits<int8_t>("-128", "127");
    checkLimits<int16_t>("-32768", "32767");
    checkLimits<int32_t>("-2147483648", "2147483647");
    checkLimits<int64_t>("-9223372036854775808", "9223372036854775807");
    checkLimits<uint8_t>("0", "255");
    checkLimits<uint16_t>("0", "65535");
    checkLimits<uint32_t>("0", "4294967295");
    checkLimits<uint64_t>("0", "18446744073709551615");
    CHECK(text(fromInteger(int8_t { -1 })) == "-1");
    CHECK(toInteger<int32_t>(big("-1")) == -1);
}

TEST_CASE("Bigint.from_floats")
{
    struct Row
    {
        double value = 0;
        std::string_view text;
    };

    for (auto const& row: {
             Row { .value = 0.0, .text = "0" },
             Row { .value = -0.0, .text = "0" },
             Row { .value = 0.999, .text = "0" },
             Row { .value = -0.999, .text = "0" },
             Row { .value = 2.5, .text = "2" },
             Row { .value = -2.5, .text = "-2" },
             Row { .value = 4503599627370495.5, .text = "4503599627370495" },
             Row { .value = 0x1p63, .text = "9223372036854775808" },
             Row { .value = -0x1p64, .text = "-18446744073709551616" },
             Row { .value = 0x1.8p65, .text = "55340232221128654848" },
             Row { .value = 1e23, .text = "99999999999999991611392" },
             Row { .value = std::numeric_limits<double>::denorm_min(), .text = "0" },
         })
        CHECK(text(fromFloat(row.value).value()) == row.text);

    CHECK(fromFloat(0x1p1023) == powerOfTwo(1023));
    CHECK(fromFloat(0x1.8p100F) == multiply(big("3"), powerOfTwo(99)).value());
    CHECK(fromFloat(std::numeric_limits<double>::max()) == subtract(powerOfTwo(1024), powerOfTwo(1024 - 53)));
    CHECK(fromFloat(std::numeric_limits<double>::quiet_NaN()) == std::nullopt);
    CHECK(fromFloat(std::numeric_limits<double>::infinity()) == std::nullopt);
    CHECK(fromFloat(-std::numeric_limits<double>::infinity()) == std::nullopt);
    CHECK(fromFloat(std::numeric_limits<float>::infinity()) == std::nullopt);
}

TEST_CASE("Bigint.to_f64")
{
    CHECK(toDouble(Bigint {}) == 0.0);
    CHECK_FALSE(std::signbit(toDouble(Bigint {})));
    CHECK(toDouble(big("-3")) == -3.0);
    CHECK(toDouble(big("9223372036854775807")) == 0x1p63);
    CHECK(toDouble(big("18446744073709551616")) == 0x1p64);

    // Ties go to the even neighbour, also if only a far digit breaks them.
    CHECK(toDouble(big("9007199254740993")) == 9007199254740992.0);
    CHECK(toDouble(big("9007199254740995")) == 9007199254740996.0);
    CHECK(toDouble(big("-9007199254740993")) == -9007199254740992.0);
    auto const tie = add(powerOfTwo(200), powerOfTwo(200 - 53));
    CHECK(toDouble(tie) == 0x1p200);
    CHECK(toDouble(add(tie, big("1"))) == 0x1.0000000000001p200);
    CHECK(toDouble(subtract(tie, big("1"))) == 0x1p200);
    CHECK(toDouble(subtract(powerOfTwo(200), big("1"))) == 0x1p200);

    auto const infinity = std::numeric_limits<double>::infinity();
    auto const greatest = std::numeric_limits<double>::max();
    auto const middle = subtract(powerOfTwo(1024), powerOfTwo(1024 - 54));
    CHECK(toDouble(fromFloat(greatest).value()) == greatest);
    CHECK(toDouble(subtract(middle, big("1"))) == greatest);
    CHECK(toDouble(middle) == infinity);
    CHECK(toDouble(negate(middle)) == -infinity);
    CHECK(toDouble(powerOfTwo(1024)) == infinity);
    CHECK(toDouble(negate(powerOfTwo(100'000))) == -infinity);
}

TEST_CASE("Bigint.to_f32")
{
    CHECK(toFloat(Bigint {}) == 0.0F);
    CHECK(toFloat(big("-16777217")) == -16777216.0F);
    CHECK(toFloat(big("16777219")) == 16777220.0F);
    CHECK(toFloat(big("18446744073709551615")) == 0x1p64F);

    // Just above the middle of two neighbours. Rounded to f64 first it would be the middle, and then go down.
    for (auto const exponent: { 60, 100 })
    {
        auto const value = add(add(powerOfTwo(exponent), powerOfTwo(exponent - 24)), big("1"));
        auto const expected = std::ldexp(0x1.000002p0F, exponent);
        CHECK(toFloat(value) == expected);
        CHECK(static_cast<float>(toDouble(value)) != expected);
    }

    auto const infinity = std::numeric_limits<float>::infinity();
    auto const greatest = std::numeric_limits<float>::max();
    auto const middle = subtract(powerOfTwo(128), powerOfTwo(128 - 25));
    CHECK(toFloat(fromFloat(greatest).value()) == greatest);
    CHECK(toFloat(subtract(middle, big("1"))) == greatest);
    CHECK(toFloat(middle) == infinity);
    CHECK(toFloat(negate(middle)) == -infinity);
    CHECK(toFloat(powerOfTwo(1000)) == infinity);
}

TEST_CASE("Bigint.floats_there_and_back")
{
    auto numbers = Numbers {};
    for ([[maybe_unused]] auto const round: std::views::iota(0, 1000))
    {
        auto const value = std::bit_cast<double>(numbers.bits());
        if (!std::isfinite(value))
            continue;
        CHECK(toDouble(fromFloat(value).value()) == std::trunc(value));
        // Within 64 bits the compiler's own conversions have to agree.
        auto const bits = numbers.bits() >> (numbers.bits() % 64);
        CHECK(toDouble(fromInteger(bits)) == static_cast<double>(bits));
        CHECK(toFloat(fromInteger(bits)) == static_cast<float>(bits));
    }
}
