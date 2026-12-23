// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace endo::frontend::syntax
{

/// Whose rules a source follows.
enum class Dialect : uint8_t
{
    File,   ///< A file. A command starts with `&`.
    Prompt, ///< A typed line. A command starts with its name, and the names in scope decide what one is.
};

} // namespace endo::frontend::syntax
