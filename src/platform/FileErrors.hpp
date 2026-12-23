// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string_view>

namespace endo::platform
{

/// Tells whether renaming failed only because the new name is on another file system, so that copying can
/// help.
///
/// core::platform::FileSystem gives an error only as a text, whose wording depends on the system, the C++
/// library and the language of the user. So this looks for the text that the same library has for that error.
/// @param reason The error that FileSystem::rename() returned.
/// @return Whether that is the reason.
[[nodiscard]] bool isOtherFileSystem(std::string_view reason);

} // namespace endo::platform
