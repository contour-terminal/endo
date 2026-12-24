// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <vector>

#include <frontend/syntax/Syntax.hpp>
#include <typedtree/Types.hpp>

/// @file EndingsSizes.hpp
/// How large values are, compared with a parameter of a function around them. findEndings() needs it.

namespace endo::frontend
{

/// Identifies a parameter of a function that can call itself.
enum class ParameterId : uint32_t
{
};

/// What a value is, compared with a parameter.
enum class SizeRelation : uint8_t
{
    Unknown,      ///< Nothing is known.
    Same,         ///< It is the same value.
    Part,         ///< It is in it, so it is smaller: a tail, an element, a field, or what a case holds.
    PartElements, ///< It is a list whose elements are parts.
    Less,         ///< A whole number minus a literal from 1 up.
    More,         ///< A whole number plus a literal from 1 up.
    Divided,      ///< A whole number divided by a literal from 2 up.
    Remainder,    ///< What is left after a division by the parameter.
};

/// The size of a value.
struct Size
{
    SizeRelation relation { SizeRelation::Unknown }; ///< What it is.
    ParameterId parameter {};                        ///< Compared with which parameter; 0 if unknown.
    bool operator==(Size const&) const = default;
};

/// @param whole The size of a tuple, record, case or list.
/// @return The size of what is directly in it.
[[nodiscard]] Size sizeOfPart(Size whole) noexcept;

/// @param list The size of a list.
/// @return That of its elements.
[[nodiscard]] Size sizeOfElement(Size list) noexcept;

/// @param list The size of a list.
/// @return That of the list behind its first element.
[[nodiscard]] Size sizeOfRest(Size list) noexcept;

/// @param op An operator.
/// @param right Its right operand.
/// @return What `x op right` is, compared with the whole number `x`. Unknown unless `right` is a literal.
[[nodiscard]] SizeRelation stepOf(syntax::BinaryOp op, syntax::Expr const& right);

/// On which side a condition limits a number.
enum class Bound : uint8_t
{
    Unknown, ///< It depends on the number, but nobody knows how.
    Below,   ///< The number is below something, so counting up ends.
    Above,   ///< The number is above something, so counting down ends.
};

/// @param op An operator.
/// @return Whether it compares two values.
[[nodiscard]] bool isComparison(syntax::BinaryOp op) noexcept;

/// @param comparison A comparison of whole numbers.
/// @param operand One of its operands.
/// @param holds Whether the comparison holds, or its opposite.
/// @param type The type of the operands.
/// @return How the operand is limited; none if this is true for every number of the type, as `n >= 0` for one
///         without a sign.
[[nodiscard]] std::optional<Bound> boundOf(syntax::Binary const& comparison,
                                           syntax::Expr const& operand,
                                           bool holds,
                                           typedtree::Primitive type);

/// @param step How a number changes.
/// @param bound How it is limited.
/// @return Whether the number may get to the end of what the limit allows.
[[nodiscard]] bool leadsTo(SizeRelation step, Bound bound) noexcept;

/// The type of a function that is called.
struct CalleeType
{
    typedtree::TypeTable const* types = nullptr; ///< Has the type.
    typedtree::TypeId type {};                   ///< The type.
    std::vector<uint32_t> variables; ///< The variables for which each use of the function has other types.
};

/// Tells from the type of a function what it can give to the functions that it takes, and in its result. A
/// function knows nothing about a type `'a`, so each value of it comes from an argument.
class CallSizes
{
  public:
    /// @param callee The type of the function; its table must outlive this object.
    explicit CallSizes(CalleeType callee);

    /// @param index The number of an argument.
    /// @return Whether the parameter for it has a function type. The sizes of all other arguments must be
    /// known
    ///         before those of what such an argument is given.
    [[nodiscard]] bool takesFunction(std::size_t index) const;

    /// @param index The number of an argument that is a function.
    /// @param arguments The sizes of the arguments of the call; those of functions do not matter. There can
    /// be
    ///                  fewer than parameters.
    /// @return The sizes of what that function is called with.
    [[nodiscard]] std::vector<Size> givenTo(std::size_t index, std::span<Size const> arguments);

    /// @param arguments The sizes of the arguments of the call.
    /// @return The size of the result.
    [[nodiscard]] Size ofResult(std::span<Size const> arguments);

  private:
    /// @return The size of a value of a type that the function makes or passes on.
    [[nodiscard]] Size sizeOf(typedtree::TypeId type, std::span<Size const> arguments);
    /// @return The size of all values of a variable, if they are all known.
    [[nodiscard]] Size sizeOfVariable(uint32_t variable, std::span<Size const> arguments);
    [[nodiscard]] Size computeVariable(uint32_t variable, std::span<Size const> arguments) const;
    [[nodiscard]] std::optional<uint32_t> variableIn(typedtree::TypeId type) const;

    CalleeType _callee;
    std::vector<typedtree::TypeId> _parameters;
    typedtree::TypeId _result {};
    std::map<uint32_t, Size> _known; ///< The sizes of variables that were asked for.
};

} // namespace endo::frontend
