// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <string_view>

#include <frontend/check/LoweringNames.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <frontend/syntax/Table.hpp>

/// The built-in types of numbers with a unit in the typed tree.
namespace endo::frontend
{

/// How a number with a unit is stored.
struct QuantityInfo
{
    syntax::Quantity quantity; ///< What the unit measures.
    std::string_view type;     ///< Its type, a built-in record with one field.
    std::string_view field;    ///< The field, with the bytes or milliseconds.
    CalledFunction function;   ///< The built-in function that makes a value from them.
};

/// One row for each value of syntax::Quantity.
inline constexpr auto QuantityInfos = std::to_array<QuantityInfo>({
    { .quantity = syntax::Quantity::Size, .type = "Size", .field = "bytes", .function = "Size.fromBytes" },
    { .quantity = syntax::Quantity::Time,
      .type = "TimeSpan",
      .field = "milliseconds",
      .function = "TimeSpan.fromMilliseconds" },
});

/// @param quantity What a unit measures.
/// @return How such a number is stored.
[[nodiscard]] constexpr QuantityInfo const& quantityInfo(syntax::Quantity quantity)
{
    return *syntax::findRow(QuantityInfos, quantity, &QuantityInfo::quantity);
}

} // namespace endo::frontend
