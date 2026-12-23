// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <charconv>
#include <cstddef>
#include <optional>
#include <string_view>
#include <system_error>

namespace endo::test
{

/// One of several parts of all tests, so that they can run side by side. The tests are dealt out in turn:
/// each one is in exactly one part, also one that is new, and tests that lie together and take long are
/// spread.
struct Shard
{
    std::size_t number = 1; ///< Which part, from 1.
    std::size_t count = 1;  ///< How many there are.

    /// @param index The position of a test among all tests.
    /// @return Whether it is in this part.
    [[nodiscard]] constexpr bool contains(std::size_t index) const noexcept
    {
        return index % count == number - 1;
    }

    bool operator==(Shard const&) const = default;
};

/// @param text A part, as in `2/8`.
/// @return The part; nothing if the text has another form, or if there is no such part.
[[nodiscard]] inline std::optional<Shard> parseShard(std::string_view text)
{
    auto const numberIn = [](std::string_view digits) -> std::optional<std::size_t> {
        auto value = std::size_t { 0 };
        auto const [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
        if (error != std::errc {} || end != digits.data() + digits.size())
            return std::nullopt;
        return value;
    };
    auto const slash = text.find('/');
    if (slash == std::string_view::npos)
        return std::nullopt;
    auto const number = numberIn(text.substr(0, slash));
    auto const count = numberIn(text.substr(slash + 1));
    if (!number || !count || *number == 0 || *number > *count)
        return std::nullopt;
    return Shard { .number = *number, .count = *count };
}

} // namespace endo::test
