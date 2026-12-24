// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>
#include <string>
#include <string_view>

/// @file Messages.hpp
/// Texts one after the other in a stream of bytes: the length in digits, a line feed, and the text.
namespace endo::verifier
{

/// @return A text as it is sent.
[[nodiscard]] std::string messageOf(std::string_view text);

/// Puts texts together again from parts of any size.
class MessageReader
{
  public:
    /// @param bytes What has arrived.
    void add(std::string_view bytes) { _bytes += bytes; }

    /// @return The next text; nothing as long as it is not whole.
    [[nodiscard]] std::optional<std::string> next();

    /// @return Whether what has arrived cannot be a message, so that none follows any more.
    [[nodiscard]] bool isBroken() const noexcept { return _isBroken; }

  private:
    std::string _bytes;
    bool _isBroken = false;
};

} // namespace endo::verifier
