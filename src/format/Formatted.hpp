// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>

namespace endo::format
{

/// A formatted file.
struct Formatted
{
    std::string text; ///< The text.

    /// What the formatter got wrong: a line for each statement that stays as written because formatting it
    /// would have changed the program or lost a comment. Each ends with a line feed. Empty as it should be.
    std::string faults;
};

} // namespace endo::format
