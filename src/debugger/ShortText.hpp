// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

/// @file ShortText.hpp
/// The text of a value for somebody who looks at a stopped program.

namespace endo::debugger
{

/// How many characters of a value are shown. What is longer ends with `…`.
inline constexpr auto MaxValueLength = std::size_t { 200 };

/// How deep parts are shown inside of parts.
inline constexpr auto MaxDepth = 20;

/// What stands for a value that cannot be read. It takes a mistake of endo to see it.
inline constexpr auto Unreadable = std::string_view { "<not readable>" };

/// The text of a value, up to the length that is shown.
class ShortText
{
  public:
    void append(std::string_view more)
    {
        for (auto const byte: more)
        {
            // Each character has exactly one byte that is none of the following ones.
            if ((static_cast<unsigned char>(byte) & 0b1100'0000U) != 0b1000'0000U)
            {
                if (_length == MaxValueLength)
                {
                    _isFull = true;
                    return;
                }
                ++_length;
            }
            _text += byte;
        }
    }

    [[nodiscard]] bool isFull() const noexcept { return _isFull; }

    [[nodiscard]] std::string take() && { return std::move(_isFull ? _text += "…" : _text); }

  private:
    std::string _text;
    std::size_t _length = 0; ///< In characters.
    bool _isFull = false;    ///< Whether something was left out.
};

} // namespace endo::debugger
