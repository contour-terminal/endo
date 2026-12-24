// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace endo::frontend
{

/// What a file says of a command that only the prompt has.
struct PromptOnlyText
{
    std::string message; ///< What is wrong.
    std::string hint;    ///< What to write instead; empty if there is nothing.
};

/// @param name The name of a command.
/// @param words The words behind it, as far as they are known; the hint for `bind` has them.
/// @return What to say of it in a file; nothing if files have it, or if there is no such command.
[[nodiscard]] std::optional<PromptOnlyText> promptOnlyText(std::string_view name,
                                                           std::span<std::string const> words = {});

} // namespace endo::frontend
