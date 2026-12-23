// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <iterator>
#include <limits>
#include <ranges>

#include <runtime/Bigint.hpp>

namespace endo::runtime::bigint
{

namespace
{
    using Digits = std::vector<uint32_t>;
    using DigitSpan = std::span<uint32_t const>;

    constexpr auto DigitBits = std::size_t { 32 };
    /// The base of the digits.
    constexpr auto Base = uint64_t { 1 } << DigitBits;

    /// Decimal text is converted in chunks of this many characters, the most whose value fits in a digit.
    constexpr auto ChunkLength = std::size_t { 9 };
    /// 10 to the power of ChunkLength.
    constexpr auto ChunkBase = uint32_t { 1'000'000'000 };

    /// The numbers from 0 up to before @p count.
    auto indices(std::size_t count)
    {
        return std::views::iota(std::size_t { 0 }, count);
    }

    constexpr uint32_t lowDigit(uint64_t value)
    {
        return static_cast<uint32_t>(value & (Base - 1));
    }

    constexpr uint32_t highDigit(uint64_t value)
    {
        return static_cast<uint32_t>(value >> DigitBits);
    }

    constexpr Sign opposite(Sign sign)
    {
        return sign == Sign::Negative ? Sign::NonNegative : Sign::Negative;
    }

    /// Counts the steps of one operation and asks the question when it is time to.
    class Progress
    {
      public:
        /// @param question Must outlive this object.
        explicit Progress(StopQuestion const& question): _question { &question } {}

        /// Tells that the operation is about to work on @p steps more digits.
        [[nodiscard]] Continuation advance(std::size_t steps)
        {
            _steps += steps;
            if (_steps < StepsPerQuestion)
                return Continuation::GoOn;
            _steps = 0;
            return *_question ? (*_question)() : Continuation::GoOn;
        }

      private:
        StopQuestion const* _question; ///< Never null.
        std::size_t _steps = 0;        ///< Since the last question.
    };

    std::strong_ordering compareMagnitudes(DigitSpan left, DigitSpan right)
    {
        if (left.size() != right.size())
            return left.size() <=> right.size();
        for (auto const i: indices(left.size()) | std::views::reverse)
            if (left[i] != right[i])
                return left[i] <=> right[i];
        return std::strong_ordering::equal;
    }

    Digits sumOf(DigitSpan left, DigitSpan right)
    {
        auto const& longer = left.size() < right.size() ? right : left;
        auto const& shorter = left.size() < right.size() ? left : right;
        auto sum = Digits {};
        sum.reserve(longer.size() + 1);
        auto carry = uint64_t { 0 };
        for (auto const i: indices(longer.size()))
        {
            carry += uint64_t { longer[i] } + (i < shorter.size() ? shorter[i] : 0);
            sum.push_back(lowDigit(carry));
            carry = highDigit(carry);
        }
        sum.push_back(lowDigit(carry));
        return sum;
    }

    /// @p left must not be less than @p right.
    Digits differenceOf(DigitSpan left, DigitSpan right)
    {
        auto difference = Digits {};
        difference.reserve(left.size());
        auto borrow = uint64_t { 0 };
        for (auto const i: indices(left.size()))
        {
            auto const subtrahend = (i < right.size() ? right[i] : 0) + borrow;
            borrow = left[i] < subtrahend ? 1 : 0;
            difference.push_back(lowDigit((borrow * Base) + left[i] - subtrahend));
        }
        return difference;
    }

    /// The sum of @p left and of a number with the magnitude @p right and the sign @p rightSign.
    Bigint addSigned(BigintView left, DigitSpan right, Sign rightSign)
    {
        if (left.sign() == rightSign)
            return Bigint { sumOf(left.digits(), right), rightSign };
        if (std::is_lt(compareMagnitudes(left.digits(), right)))
            return Bigint { differenceOf(right, left.digits()), rightSign };
        return Bigint { differenceOf(left.digits(), right), left.sign() };
    }

    /// The product, or `TooLarge` or `Stopped`.
    std::expected<Bigint, Error> multiply(BigintView left, BigintView right, Progress& progress)
    {
        if (left.isZero() || right.isZero())
            return Bigint {};
        // The product has as many digits as both operands together, or one less.
        auto const length = left.digits().size() + right.digits().size();
        if (length - 1 > MaxDigits)
            return std::unexpected { Error::TooLarge };

        auto const isLeftShorter = left.digits().size() < right.digits().size();
        auto const shorter = isLeftShorter ? left.digits() : right.digits();
        auto const longer = isLeftShorter ? right.digits() : left.digits();
        auto product = Digits(length);
        for (auto const i: indices(shorter.size()))
        {
            if (progress.advance(longer.size()) == Continuation::Stop)
                return std::unexpected { Error::Stopped };
            auto carry = uint64_t { 0 };
            for (auto const j: indices(longer.size()))
            {
                // At most (Base - 1)^2 + 2 (Base - 1), which is Base^2 - 1.
                carry += (uint64_t { shorter[i] } * longer[j]) + product[i + j];
                product[i + j] = lowDigit(carry);
                carry = highDigit(carry);
            }
            product[i + longer.size()] = lowDigit(carry);
        }

        auto result =
            Bigint { std::move(product), left.sign() == right.sign() ? Sign::NonNegative : Sign::Negative };
        if (result.digits().size() > MaxDigits)
            return std::unexpected { Error::TooLarge };
        return result;
    }

    /// @p digits times 2 to the power of @p shift, with room for that: the result has as many more digits as
    /// `shift / DigitBits`, and always one more after them, which may be zero.
    Digits shiftedLeft(DigitSpan digits, std::size_t shift)
    {
        auto shifted = Digits(shift / DigitBits);
        shifted.reserve(shifted.size() + digits.size() + 1);
        auto carry = uint32_t { 0 };
        for (auto const digit: digits)
        {
            auto const wide = uint64_t { digit } << (shift % DigitBits);
            shifted.push_back(lowDigit(wide) | carry);
            carry = highDigit(wide);
        }
        shifted.push_back(carry);
        return shifted;
    }

    /// Divides @p digits in place by @p divisor.
    /// @return The remainder.
    uint32_t divideInPlace(std::span<uint32_t> digits, uint32_t divisor)
    {
        auto rest = uint64_t { 0 };
        for (auto& digit: digits | std::views::reverse)
        {
            auto const dividend = (rest << DigitBits) | digit;
            digit = lowDigit(dividend / divisor);
            rest = dividend % divisor;
        }
        return lowDigit(rest);
    }

    /// Estimates a digit of a quotient (Knuth, step D3).
    /// @param dividend What is left of the dividend at this digit: one digit more than the divisor.
    /// @param divisor At least two digits, of which the last has its highest bit set.
    /// @return The digit, or rarely one more than it.
    uint64_t estimateDigit(DigitSpan dividend, DigitSpan divisor)
    {
        auto const length = divisor.size();
        auto const first = uint64_t { divisor[length - 1] };
        auto const second = uint64_t { divisor[length - 2] };
        auto const numerator = (uint64_t { dividend[length] } << DigitBits) | dividend[length - 1];
        auto estimate = numerator / first;
        auto rest = numerator % first;
        while (rest < Base
               && (estimate >= Base || estimate * second > ((rest << DigitBits) | dividend[length - 2])))
        {
            --estimate;
            rest += first;
        }
        return estimate;
    }

    /// Subtracts @p factor times @p divisor from @p dividend, which has one digit more, modulo its size
    /// (Knuth, step D4).
    /// @return 1 if the exact result is below zero, otherwise 0.
    uint32_t subtractMultiple(std::span<uint32_t> dividend, DigitSpan divisor, uint64_t factor)
    {
        auto borrow = uint64_t { 0 };
        for (auto const i: indices(divisor.size()))
        {
            auto const product = (factor * divisor[i]) + borrow;
            borrow = uint64_t { highDigit(product) } + (dividend[i] < lowDigit(product) ? 1 : 0);
            dividend[i] -= lowDigit(product);
        }
        auto& last = dividend[divisor.size()];
        auto const isBelowZero = last < borrow;
        last -= lowDigit(borrow);
        return isBelowZero ? 1 : 0;
    }

    /// Adds @p divisor to @p dividend, which has one digit more, modulo its size (Knuth, step D6).
    void addBack(std::span<uint32_t> dividend, DigitSpan divisor)
    {
        auto carry = uint64_t { 0 };
        for (auto const i: indices(divisor.size()))
        {
            carry += uint64_t { dividend[i] } + divisor[i];
            dividend[i] = lowDigit(carry);
            carry = highDigit(carry);
        }
        dividend[divisor.size()] += lowDigit(carry);
    }

    /// The magnitudes of quotient and remainder.
    struct Magnitudes
    {
        Digits quotient;
        Digits remainder;
    };

    /// Algorithm D of Knuth, The Art of Computer Programming, volume 2, 4.3.1.
    /// @param dividend Not shorter than the divisor.
    /// @param divisor At least two digits.
    std::expected<Magnitudes, Error> divideLong(DigitSpan dividend, DigitSpan divisor, Progress& progress)
    {
        // Shifted so that the divisor's highest bit is set, which keeps the estimates close.
        auto const shift = static_cast<std::size_t>(std::countl_zero(divisor.back()));
        auto rest = shiftedLeft(dividend, shift);
        auto const shiftedDivisor = shiftedLeft(divisor, shift);
        auto const length = divisor.size();
        auto const normalized = DigitSpan { shiftedDivisor }.first(length);

        auto quotient = Digits(dividend.size() - length + 1);
        for (auto const i: indices(quotient.size()) | std::views::reverse)
        {
            if (progress.advance(length) == Continuation::Stop)
                return std::unexpected { Error::Stopped };
            auto const part = std::span { rest }.subspan(i, length + 1);
            auto const estimate = estimateDigit(part, normalized);
            auto const excess = subtractMultiple(part, normalized, estimate);
            if (excess != 0)
                addBack(part, normalized);
            quotient[i] = lowDigit(estimate - excess);
        }

        // Shift back.
        rest.resize(length);
        auto carry = uint32_t { 0 };
        for (auto& digit: rest | std::views::reverse)
        {
            auto const wide = ((uint64_t { carry } << DigitBits) | digit) >> shift;
            carry = digit;
            digit = lowDigit(wide);
        }
        return Magnitudes { .quotient = std::move(quotient), .remainder = std::move(rest) };
    }

    std::expected<Magnitudes, Error> divideMagnitudes(DigitSpan dividend,
                                                      DigitSpan divisor,
                                                      Progress& progress)
    {
        if (dividend.size() < divisor.size())
            return Magnitudes { .remainder = Digits { dividend.begin(), dividend.end() } };
        if (divisor.size() > 1)
            return divideLong(dividend, divisor, progress);
        auto quotient = Digits { dividend.begin(), dividend.end() };
        auto const rest = divideInPlace(quotient, divisor.front());
        return Magnitudes { .quotient = std::move(quotient), .remainder = { rest } };
    }

    /// How many bits the magnitude of @p value has.
    std::size_t bitLength(BigintView value)
    {
        if (value.isZero())
            return 0;
        return (value.digits().size() * DigitBits)
               - static_cast<std::size_t>(std::countl_zero(value.digits().back()));
    }

    /// The highest 64 bits of the magnitude of @p value, or all of them if it has fewer. The lowest one is
    /// also set if any of the bits left out is, so that rounding this to fewer than 63 bits rounds the value.
    uint64_t highestBits(BigintView value)
    {
        constexpr auto Width = std::size_t { 64 };
        auto const digits = value.digits();
        auto const length = bitLength(value);
        auto const skipped = length > Width ? length - Width : 0;
        auto const start = skipped / DigitBits;
        auto const shift = skipped % DigitBits;

        auto bits = uint64_t { 0 };
        for (auto const i: indices(digits.size() - start))
        {
            auto const digit = uint64_t { digits[start + i] };
            bits |= i == 0 ? digit >> shift : digit << ((i * DigitBits) - shift);
        }
        auto const isAnySkipped =
            std::ranges::any_of(digits.first(start), [](uint32_t digit) { return digit != 0; })
            || (skipped != 0 && (digits[start] & ((uint32_t { 1 } << shift) - 1)) != 0);
        return bits | (isAnySkipped ? 1 : 0);
    }

    /// See toDouble() and toFloat().
    template <typename Float>
    Float nearest(BigintView value)
    {
        using Limits = std::numeric_limits<Float>;
        static_assert(Limits::is_iec559 && Limits::digits < 63);
        auto const length = bitLength(value);
        auto const magnitude = [&] {
            if (length > static_cast<std::size_t>(Limits::max_exponent))
                return Limits::infinity();
            // This is the only step that rounds.
            auto const rounded = static_cast<Float>(highestBits(value));
            return std::ldexp(rounded, length > 64 ? static_cast<int>(length) - 64 : 0);
        }();
        return value.isNegative() ? -magnitude : magnitude;
    }

    /// Whether the power is certain to have more than MaxDigits digits. A few that are too large by less than
    /// a bit are not recognised here; multiply() refuses them.
    /// @param base Its magnitude is at least 2.
    bool isPowerTooLarge(BigintView base, uint64_t exponent)
    {
        constexpr auto MaxBits = MaxDigits * DigitBits;
        auto const length = bitLength(base);
        // The base is at least 2^(length - 1), so this many bits are exceeded for certain.
        if (exponent > (MaxBits - 1) / (length - 1))
            return true;
        // The logarithm is closer, but not exact. The allowance is far above its error.
        constexpr auto Allowance = 0.001;
        auto const logarithm = std::log2(static_cast<double>(highestBits(base)))
                               + static_cast<double>(length > 64 ? length - 64 : 0);
        return logarithm * static_cast<double>(exponent) > static_cast<double>(MaxBits) + Allowance;
    }
} // namespace

Bigint negate(BigintView value)
{
    return Bigint { Digits { value.digits().begin(), value.digits().end() }, opposite(value.sign()) };
}

Bigint add(BigintView left, BigintView right)
{
    return addSigned(left, right.digits(), right.sign());
}

Bigint subtract(BigintView left, BigintView right)
{
    return addSigned(left, right.digits(), opposite(right.sign()));
}

std::expected<Bigint, Error> multiply(BigintView left, BigintView right, StopQuestion const& question)
{
    auto progress = Progress { question };
    return multiply(left, right, progress);
}

std::expected<Division, Error> divideWithRemainder(BigintView dividend,
                                                   BigintView divisor,
                                                   StopQuestion const& question)
{
    if (divisor.isZero())
        return std::unexpected { Error::DivisionByZero };
    auto progress = Progress { question };
    return divideMagnitudes(dividend.digits(), divisor.digits(), progress)
        .transform([&](Magnitudes magnitudes) {
            auto const sign = dividend.sign() == divisor.sign() ? Sign::NonNegative : Sign::Negative;
            return Division { .quotient = Bigint { std::move(magnitudes.quotient), sign },
                              .remainder = Bigint { std::move(magnitudes.remainder), dividend.sign() } };
        });
}

std::expected<Bigint, Error> divide(BigintView dividend, BigintView divisor, StopQuestion const& question)
{
    return divideWithRemainder(dividend, divisor, question).transform([](Division division) {
        return std::move(division.quotient);
    });
}

std::expected<Bigint, Error> remainder(BigintView dividend, BigintView divisor, StopQuestion const& question)
{
    return divideWithRemainder(dividend, divisor, question).transform([](Division division) {
        return std::move(division.remainder);
    });
}

std::expected<Bigint, Error> power(BigintView base, BigintView exponent, StopQuestion const& question)
{
    if (exponent.isNegative())
        return std::unexpected { Error::NegativeExponent };
    if (exponent.isZero())
        return fromMagnitude(1, Sign::NonNegative);
    if (bitLength(base) <= 1)
    {
        // 0, 1 or -1, which stay small however large the exponent is.
        auto const isOdd = exponent.digits().front() % 2 != 0;
        return Bigint { Digits { base.digits().begin(), base.digits().end() },
                        isOdd ? base.sign() : Sign::NonNegative };
    }
    auto const count = toUnsigned(exponent);
    if (!count || isPowerTooLarge(base, *count))
        return std::unexpected { Error::TooLarge };

    // From the highest bit of the exponent down, so that nothing calculated is larger than the result.
    auto progress = Progress { question };
    auto result = std::expected<Bigint, Error> { Bigint {
        Digits { base.digits().begin(), base.digits().end() }, base.sign() } };
    for (auto const bit: std::views::iota(0, std::bit_width(*count) - 1) | std::views::reverse)
    {
        result = multiply(*result, *result, progress);
        if (result && ((*count >> bit) & 1) != 0)
            result = multiply(*result, base, progress);
        if (!result)
            break;
    }
    return result;
}

std::expected<Bigint, Error> power(BigintView base, int64_t exponent, StopQuestion const& question)
{
    return power(base, fromInteger(exponent).view(), question);
}

std::strong_ordering compare(BigintView left, BigintView right) noexcept
{
    if (left.sign() != right.sign())
        return left.isNegative() ? std::strong_ordering::less : std::strong_ordering::greater;
    return left.isNegative() ? compareMagnitudes(right.digits(), left.digits())
                             : compareMagnitudes(left.digits(), right.digits());
}

Bigint fromMagnitude(uint64_t magnitude, Sign sign)
{
    return Bigint { Digits { lowDigit(magnitude), highDigit(magnitude) }, sign };
}

std::optional<Bigint> fromFloat(double value)
{
    if (!std::isfinite(value))
        return std::nullopt;
    auto const sign = value < 0 ? Sign::Negative : Sign::NonNegative;
    auto const whole = std::trunc(std::abs(value));
    if (whole < 0x1p64)
        return fromMagnitude(static_cast<uint64_t>(whole), sign);

    // A whole number of 64 bits, then as many zero bits as the exponent says.
    auto exponent = 0;
    auto const highest = static_cast<uint64_t>(std::ldexp(std::frexp(whole, &exponent), 64));
    auto const magnitude = fromMagnitude(highest, Sign::NonNegative);
    return Bigint { shiftedLeft(magnitude.digits(), static_cast<std::size_t>(exponent - 64)), sign };
}

std::optional<int64_t> toSigned(BigintView value) noexcept
{
    auto const bits = bitLength(value) > 64 ? std::nullopt : std::optional { highestBits(value) };
    auto const limit = (uint64_t { 1 } << 63) - (value.isNegative() ? 0 : 1);
    if (!bits || *bits > limit)
        return std::nullopt;
    // Negating as an unsigned number also works for the least i64.
    return static_cast<int64_t>(value.isNegative() ? 0 - *bits : *bits);
}

std::optional<uint64_t> toUnsigned(BigintView value) noexcept
{
    if (value.isNegative() || bitLength(value) > 64)
        return std::nullopt;
    return highestBits(value);
}

double toDouble(BigintView value) noexcept
{
    return nearest<double>(value);
}

float toFloat(BigintView value) noexcept
{
    return nearest<float>(value);
}

std::expected<std::string, Error> toText(BigintView value, StopQuestion const& question)
{
    if (value.isZero())
        return "0";

    // Chunks of decimal digits, the least significant first.
    auto progress = Progress { question };
    auto rest = Digits { value.digits().begin(), value.digits().end() };
    auto chunks = Digits {};
    while (!rest.empty())
    {
        if (progress.advance(rest.size()) == Continuation::Stop)
            return std::unexpected { Error::Stopped };
        chunks.push_back(divideInPlace(rest, ChunkBase));
        if (rest.back() == 0)
            rest.pop_back();
    }

    auto text = std::string {};
    text.reserve((chunks.size() * ChunkLength) + 1);
    if (value.isNegative())
        text += '-';
    text += std::to_string(chunks.back());
    for (auto const chunk: chunks | std::views::reverse | std::views::drop(1))
    {
        auto const digits = std::to_string(chunk);
        text.append(ChunkLength - digits.size(), '0');
        text += digits;
    }
    return text;
}

std::expected<Bigint, Error> fromText(std::string_view text, StopQuestion const& question)
{
    auto const sign = text.starts_with('-') ? Sign::Negative : Sign::NonNegative;
    auto rest = text.substr(sign == Sign::Negative ? 1 : 0);
    if (rest.empty() || !std::ranges::all_of(rest, [](char c) { return c >= '0' && c <= '9'; }))
        return std::unexpected { Error::Malformed };

    auto progress = Progress { question };
    auto digits = Digits {};
    digits.reserve((rest.size() / ChunkLength) + 1);
    while (!rest.empty())
    {
        if (progress.advance(digits.size()) == Continuation::Stop)
            return std::unexpected { Error::Stopped };
        // The first chunk is the short one, so that all others are full.
        auto const partial = rest.size() % ChunkLength;
        auto const chunk = rest.substr(0, partial == 0 ? ChunkLength : partial);
        rest.remove_prefix(chunk.size());
        auto number = uint32_t { 0 };
        std::from_chars(chunk.data(), chunk.data() + chunk.size(), number);

        auto carry = uint64_t { number };
        for (auto& digit: digits)
        {
            carry += uint64_t { digit } * ChunkBase;
            digit = lowDigit(carry);
            carry = highDigit(carry);
        }
        if (carry != 0)
            digits.push_back(lowDigit(carry));
    }
    return Bigint { std::move(digits), sign };
}

} // namespace endo::runtime::bigint
