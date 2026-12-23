// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string_view>

/// What the type inference does not handle yet. It is an error to use it, so that nothing passes silently.
namespace endo::frontend::not_supported
{

inline constexpr auto Imports = std::string_view { "names of other modules" };

} // namespace endo::frontend::not_supported
