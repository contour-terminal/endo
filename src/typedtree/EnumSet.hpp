// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <initializer_list>
#include <utility>

namespace endo::typedtree
{

/// Several values of an enum whose values are numbered from 0 and below 32.
template <typename Enum>
class EnumSet
{
  public:
    constexpr EnumSet() = default;

    /// @param values What is in the set.
    constexpr EnumSet(std::initializer_list<Enum> values)
    {
        for (auto const value: values)
            _bits |= bitOf(value);
    }

    /// @return Whether a value is in the set.
    [[nodiscard]] constexpr bool contains(Enum value) const noexcept { return (_bits & bitOf(value)) != 0; }

    /// @return Whether nothing is in the set.
    [[nodiscard]] constexpr bool empty() const noexcept { return _bits == 0; }

    /// @return Whether another set has everything that is in this one.
    [[nodiscard]] constexpr bool isSubsetOf(EnumSet other) const noexcept
    {
        return (_bits & ~other._bits) == 0;
    }

    /// @return What is in at least one of two sets.
    [[nodiscard]] constexpr EnumSet operator|(EnumSet other) const noexcept
    {
        return EnumSet { _bits | other._bits };
    }

    /// @return What is in this set, but not in the other one.
    [[nodiscard]] constexpr EnumSet operator-(EnumSet other) const noexcept
    {
        return EnumSet { _bits & ~other._bits };
    }

    constexpr bool operator==(EnumSet const&) const = default;

  private:
    constexpr explicit EnumSet(uint32_t bits): _bits { bits } {}

    [[nodiscard]] static constexpr uint32_t bitOf(Enum value) noexcept
    {
        return uint32_t { 1 } << static_cast<uint32_t>(std::to_underlying(value));
    }

    uint32_t _bits = 0;
};

} // namespace endo::typedtree
