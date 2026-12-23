// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include <frontend/syntax/Syntax.hpp>
#include <typedtree/Types.hpp>

/// What the numbers in a program stand for.
namespace endo::frontend
{

/// Whether a number is written with a fraction or an exponent.
enum class NumberForm : uint8_t
{
    Whole,    ///< `42` or `0x2A`
    Fraction, ///< `1.5` or `1e9`
};

/// @param text A number as in syntax::NumberLit.
/// @return How it is written.
[[nodiscard]] NumberForm formOf(std::string_view text);

/// @param text A number as in syntax::NumberLit.
/// @param type A number type.
/// @return Whether the type has such a value. A fraction may be rounded, but a number too large for a
///         floating point type does not fit.
[[nodiscard]] bool fits(std::string_view text, typedtree::Primitive type);

/// @param text A number as in syntax::NumberLit.
/// @param unit The unit behind it.
/// @return Whether a Size or TimeSpan can hold it, as a number of bytes or milliseconds of the type `i64`.
[[nodiscard]] bool fits(std::string_view text, syntax::Unit unit);

/// @param text A whole number as in syntax::NumberLit, of any size.
/// @return The same number in decimal digits, without zeros in front.
[[nodiscard]] std::string decimalOf(std::string_view text);

/// @param text A number as in syntax::NumberLit that fits in the type.
/// @param type `f32` or `f64`.
/// @return The value of that type that is closest to the number.
[[nodiscard]] double floatOf(std::string_view text, typedtree::Primitive type);

/// @param text A number as in syntax::NumberLit.
/// @param unit The unit behind it; the number fits.
/// @return How many bytes or milliseconds it is, rounded to a whole number.
[[nodiscard]] int64_t amountOf(std::string_view text, syntax::Unit unit);

/// Tells numbers apart that are written in different ways: `0x10` and `16` are the same.
/// @param text A number as in syntax::NumberLit.
/// @param type Its number type, which it fits.
/// @return A text that is the same for equal numbers. Whole numbers beyond 64 bits can have one for each
///         base in which they are written.
[[nodiscard]] std::string valueKey(std::string_view text, typedtree::Primitive type);

/// @param text A number as in syntax::NumberLit.
/// @param unit The unit behind it.
/// @return A text that is the same for equal sizes, and for equal times.
[[nodiscard]] std::string valueKey(std::string_view text, syntax::Unit unit);

} // namespace endo::frontend
