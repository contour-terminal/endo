// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <frontend/check/Inference.hpp>
#include <frontend/check/UnionCases.hpp>
#include <frontend/syntax/Syntax.hpp>

/// What the patterns of a program have in common, for the check whether some of them cover all values.
namespace endo::frontend
{

/// A place in a value that a pattern looks at. An element of a list pattern stands for the whole rest of the
/// list from there on, so that `[a; b]` is the same as `a :: b :: []`.
struct PatternCell
{
    syntax::Pattern const* pattern = nullptr; ///< The pattern.
    std::size_t element = 0;                  ///< For a ListPattern: the elements in front of the rest.
};

/// How the shapes of a type are related.
enum class ShapeFamily : uint8_t
{
    Single,  ///< Every value of the type has this shape: tuples, records and `()`.
    Cases,   ///< The type has a few shapes with names: unions, `bool` and lists.
    Literal, ///< One of many values: numbers and strings.
};

/// A part of a value, as a shape names it.
struct ShapePart
{
    std::string name; ///< The name of the field of a record, otherwise empty.
    PatternCell cell; ///< What the pattern says about it.
};

/// The outermost layer of a pattern.
struct PatternShape
{
    ShapeFamily family {};   ///< What other shapes the type has.
    std::string key;         ///< Differs for shapes that share no value.
    std::string prefix;      ///< What the program writes in front of the names of its cases: `Inner.`
    std::string otherPrefix; ///< The same for the cases that it does not name.
    std::span<UnionCase const> cases;  ///< For Cases: all shapes of the type, by their keys.
    std::optional<std::size_t> values; ///< For Literal: the number of values of the type, if it is small.
    std::vector<ShapePart> parts;      ///< What is inside.
};

/// @param cell A place that a pattern looks at; no OrPattern.
/// @param file The file with the pattern.
/// @param unions The unions of the file.
/// @return The shape; none for a pattern that fits every value.
[[nodiscard]] std::optional<PatternShape> shapeOf(PatternCell cell,
                                                  TypedFile const& file,
                                                  UnionCases const& unions);

/// @param cell A place that a pattern looks at.
/// @return The same without the names that `as` gives.
[[nodiscard]] PatternCell withoutNames(PatternCell cell);

/// @param cell A place that a pattern looks at.
/// @return Whether it fits every value because it is `_` or a name.
[[nodiscard]] bool isWildcard(PatternCell cell);

/// Whether the patterns of a `match` can be compared with each other.
enum class PatternState : uint8_t
{
    Sound,    ///< They can.
    HasError, ///< Something in it is wrong, and that has been reported.
};

/// @param pattern A pattern.
/// @param file The file with it.
/// @param unions The unions of the file.
/// @return Whether it and what is inside fit the types that inference found.
[[nodiscard]] PatternState stateOf(syntax::Pattern const& pattern,
                                   TypedFile const& file,
                                   UnionCases const& unions);

} // namespace endo::frontend
