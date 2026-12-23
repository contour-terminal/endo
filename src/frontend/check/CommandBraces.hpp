// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace endo::frontend
{

/// The most words that the braces of one argument can make.
inline constexpr auto MostWords = std::size_t { 10'000 };

/// What can be wrong with braces.
enum class BraceMistake : uint8_t
{
    Range,        ///< `{a..b}` with something else than two integers or two letters.
    TooManyWords, ///< More than MostWords.
};

/// A mistake in braces.
struct BraceError
{
    BraceMistake mistake {}; ///< What is wrong.
    std::size_t offset = 0;  ///< For Range: where the wrong braces start in the text.
    std::size_t length = 0;  ///< For Range: how long they are, in bytes.
};

/// Expands `{a,b}` and `{1..3}`, also in each other, in the order in which a shell does it.
/// @param text Braces with all that is in them; what stands around them is kept in each word.
/// @return The words.
[[nodiscard]] std::expected<std::vector<std::string>, BraceError> expandBraces(std::string_view text);

} // namespace endo::frontend
