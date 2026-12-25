// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <compare>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/// The arithmetic of Endo's type `bigint`, the unlimited integer.
namespace endo::runtime::bigint
{

/// The sign of a value.
enum class Sign : uint8_t
{
    NonNegative,
    Negative,
};

/// A value whose digits belong to someone else: what the operations take.
class BigintView
{
  public:
    /// The value zero.
    constexpr BigintView() noexcept = default;

    /// @param digits The magnitude in base 2^32, least significant digit first; must outlive this object.
    ///               Leading zeros are dropped.
    /// @param sign The sign; ignored for zero, which is never negative.
    constexpr explicit BigintView(std::span<uint32_t const> digits, Sign sign = Sign::NonNegative) noexcept:
        _digits { digits }
    {
        while (!_digits.empty() && _digits.back() == 0)
            _digits = _digits.first(_digits.size() - 1);
        if (!_digits.empty())
            _sign = sign;
    }

    /// @return The magnitude in base 2^32, least significant digit first and without leading zeros.
    [[nodiscard]] constexpr std::span<uint32_t const> digits() const noexcept { return _digits; }

    /// @return The sign; that of zero is `NonNegative`.
    [[nodiscard]] constexpr Sign sign() const noexcept { return _sign; }

    /// @return Whether the value is zero.
    [[nodiscard]] constexpr bool isZero() const noexcept { return _digits.empty(); }

    /// @return Whether the value is below zero.
    [[nodiscard]] constexpr bool isNegative() const noexcept { return _sign == Sign::Negative; }

  private:
    std::span<uint32_t const> _digits;
    Sign _sign = Sign::NonNegative;
};

/// A value that owns its digits: what the operations return.
class Bigint
{
  public:
    /// The value zero.
    Bigint() noexcept = default;

    /// @param digits The magnitude in base 2^32, least significant digit first. Leading zeros are dropped.
    /// @param sign The sign; ignored for zero, which is never negative.
    explicit Bigint(std::vector<uint32_t> digits, Sign sign = Sign::NonNegative) noexcept:
        _digits { std::move(digits) }
    {
        auto const value = BigintView { _digits, sign };
        _sign = value.sign();
        _digits.resize(value.digits().size());
    }

    /// @return The magnitude in base 2^32, least significant digit first and without leading zeros.
    [[nodiscard]] std::span<uint32_t const> digits() const noexcept { return _digits; }

    /// @return The sign; that of zero is `NonNegative`.
    [[nodiscard]] Sign sign() const noexcept { return _sign; }

    /// @return This value, for as long as this object lives and is not changed.
    [[nodiscard]] BigintView view() const noexcept { return BigintView { _digits, _sign }; }

    /// Same as view(), so that results can be passed on as operands.
    [[nodiscard]] operator BigintView() const noexcept { return view(); }

    /// Whether two values are equal.
    [[nodiscard]] bool operator==(Bigint const&) const noexcept = default;

  private:
    std::vector<uint32_t> _digits;
    Sign _sign = Sign::NonNegative;
};

/// Why an operation has no result.
enum class Error : uint8_t
{
    DivisionByZero,   ///< The divisor is zero.
    NegativeExponent, ///< The exponent is below zero.
    TooLarge,         ///< The result would have more than MaxDigits digits.
    Malformed,        ///< The text is not a whole number.
    Stopped,          ///< The operation was asked to stop.
};

/// The most digits in base 2^32 a product or a power may have: 4 MiB, about 10 million decimal digits.
/// multiply() and power() refuse a larger result before they allocate memory for it, except for one that is
/// too large by a single digit. The other operations need no limit, as their results are about as large as
/// their operands.
inline constexpr auto MaxDigits = std::size_t { 1 } << 20;

/// The answer to a long operation that asks whether to go on.
enum class Continuation : uint8_t
{
    GoOn,
    Stop,
};

/// What a long operation calls now and then, to learn whether to go on. An empty one stands for "always".
///
/// Operations whose time grows faster than linearly take one. They call it each time they have worked on
/// another StepsPerQuestion digits, so never for small operands, and end with Error::Stopped once it answers
/// Continuation::Stop.
using StopQuestion = std::function<Continuation()>;

/// How many digits a long operation works on, each a multiplication or a division, between two questions.
/// This takes about two milliseconds in a release build.
inline constexpr auto StepsPerQuestion = std::size_t { 1 } << 20;

/// @param value A value.
/// @return Its negation.
[[nodiscard]] Bigint negate(BigintView value);

/// @param left The first operand.
/// @param right The second operand.
/// @return The sum.
[[nodiscard]] Bigint add(BigintView left, BigintView right);

/// @param left The first operand.
/// @param right What to subtract from it.
/// @return The difference.
[[nodiscard]] Bigint subtract(BigintView left, BigintView right);

/// @param left The first operand.
/// @param right The second operand.
/// @param question Asked whether to go on.
/// @return The product, or `TooLarge` or `Stopped`.
[[nodiscard]] std::expected<Bigint, Error> multiply(BigintView left,
                                                    BigintView right,
                                                    StopQuestion const& question);

/// What a division yields.
struct Division
{
    Bigint quotient;  ///< Rounded toward zero.
    Bigint remainder; ///< Zero or of the dividend's sign.
};

/// Divides, for quotient and remainder at once.
/// @param dividend What to divide.
/// @param divisor By what.
/// @param question Asked whether to go on.
/// @return Both results, or `DivisionByZero` or `Stopped`.
[[nodiscard]] std::expected<Division, Error> divideWithRemainder(BigintView dividend,
                                                                 BigintView divisor,
                                                                 StopQuestion const& question);

/// @param dividend What to divide.
/// @param divisor By what.
/// @param question Asked whether to go on.
/// @return The quotient, rounded toward zero, or `DivisionByZero` or `Stopped`.
[[nodiscard]] std::expected<Bigint, Error> divide(BigintView dividend,
                                                  BigintView divisor,
                                                  StopQuestion const& question);

/// @param dividend What to divide.
/// @param divisor By what.
/// @param question Asked whether to go on.
/// @return What divide() leaves, zero or of the dividend's sign, or `DivisionByZero` or `Stopped`.
[[nodiscard]] std::expected<Bigint, Error> remainder(BigintView dividend,
                                                     BigintView divisor,
                                                     StopQuestion const& question);

/// @param base The base.
/// @param exponent The exponent; 0 gives 1 for every base.
/// @param question Asked whether to go on.
/// @return The power, or `NegativeExponent`, `TooLarge` or `Stopped`.
[[nodiscard]] std::expected<Bigint, Error> power(BigintView base,
                                                 BigintView exponent,
                                                 StopQuestion const& question);

/// As above, for an exponent of type `i64`.
/// @param base The base.
/// @param exponent The exponent; 0 gives 1 for every base.
/// @param question Asked whether to go on.
/// @return The power, or `NegativeExponent`, `TooLarge` or `Stopped`.
[[nodiscard]] std::expected<Bigint, Error> power(BigintView base,
                                                 int64_t exponent,
                                                 StopQuestion const& question);

/// @param left The first operand.
/// @param right The second operand.
/// @return How the first compares to the second.
[[nodiscard]] std::strong_ordering compare(BigintView left, BigintView right) noexcept;

/// The language's integer types of a fixed size.
template <typename T>
concept FixedInteger = std::same_as<T, int8_t> || std::same_as<T, int16_t> || std::same_as<T, int32_t>
                       || std::same_as<T, int64_t> || std::same_as<T, uint8_t> || std::same_as<T, uint16_t>
                       || std::same_as<T, uint32_t> || std::same_as<T, uint64_t>;

/// @param magnitude The value without its sign.
/// @param sign The sign.
/// @return The value.
[[nodiscard]] Bigint fromMagnitude(uint64_t magnitude, Sign sign);

/// @param value An integer.
/// @return The same value.
template <FixedInteger T>
[[nodiscard]] Bigint fromInteger(T value)
{
    auto const bits = static_cast<uint64_t>(static_cast<int64_t>(value));
    // Negating as an unsigned number also works for the least i64.
    return std::cmp_less(value, 0) ? fromMagnitude(0 - bits, Sign::Negative)
                                   : fromMagnitude(bits, Sign::NonNegative);
}

/// @param value A float.
/// @return It without its fraction, or nothing for `nan` and infinities.
[[nodiscard]] std::optional<Bigint> fromFloat(double value);

/// @param value A float.
/// @return It without its fraction, or nothing for `nan` and infinities.
[[nodiscard]] inline std::optional<Bigint> fromFloat(float value)
{
    return fromFloat(static_cast<double>(value));
}

/// @param value A value.
/// @return It as an `i64`, or nothing if it does not fit.
[[nodiscard]] std::optional<int64_t> toSigned(BigintView value) noexcept;

/// @param value A value.
/// @return It as a `u64`, or nothing if it does not fit.
[[nodiscard]] std::optional<uint64_t> toUnsigned(BigintView value) noexcept;

/// @tparam T The type to convert to.
/// @param value A value.
/// @return It in that type, or nothing if it does not fit.
template <FixedInteger T>
[[nodiscard]] std::optional<T> toInteger(BigintView value) noexcept
{
    auto const narrow = [](auto wide) -> std::optional<T> {
        if (!std::in_range<T>(wide))
            return std::nullopt;
        return static_cast<T>(wide);
    };
    if constexpr (std::signed_integral<T>)
        return toSigned(value).and_then(narrow);
    else
        return toUnsigned(value).and_then(narrow);
}

/// @param value A value.
/// @return The nearest `f64`, of two equally near ones the even one; an infinity if it is too large.
[[nodiscard]] double toDouble(BigintView value) noexcept;

/// @param value A value.
/// @return The nearest `f32`, of two equally near ones the even one; an infinity if it is too large. It is
///         rounded once, unlike the result of toDouble() converted to `f32`.
[[nodiscard]] float toFloat(BigintView value) noexcept;

/// @param value A value.
/// @param question Asked whether to go on.
/// @return Its decimal digits, after a `-` if it is negative, or `Stopped`.
[[nodiscard]] std::expected<std::string, Error> toText(BigintView value, StopQuestion const& question);

/// @param text Decimal digits, at least one, after an optional `-`, and nothing else. Leading zeros are fine.
/// @param question Asked whether to go on.
/// @return The value, or `Malformed` or `Stopped`.
[[nodiscard]] std::expected<Bigint, Error> fromText(std::string_view text, StopQuestion const& question);

/// An operation on two numbers that programs call as a host function.
struct Operation
{
    std::string_view name; ///< The name of the host function.
    /// Computes it.
    std::expected<Bigint, Error> (*compute)(BigintView left, BigintView right, StopQuestion const& question);
};

/// All of them. Every engine makes its host functions from this table.
inline constexpr auto Operations = std::to_array<Operation>({
    { .name = "bigint_add",
      .compute = [](BigintView left, BigintView right, StopQuestion const& /*question*/)
          -> std::expected<Bigint, Error> { return add(left, right); } },
    { .name = "bigint_subtract",
      .compute = [](BigintView left, BigintView right, StopQuestion const& /*question*/)
          -> std::expected<Bigint, Error> { return subtract(left, right); } },
    { .name = "bigint_multiply", .compute = multiply },
    { .name = "bigint_divide", .compute = divide },
    { .name = "bigint_remainder", .compute = remainder },
    { .name = "bigint_power", .compute = power },
});

} // namespace endo::runtime::bigint
