// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <string>
#include <string_view>

namespace endo
{

/// Reads a script file and strips a leading shebang line.
/// @param scriptPath The file.
/// @return The script source, or an error message ("<path>: <reason>").
[[nodiscard]] std::expected<std::string, std::string> readScriptSource(std::string_view scriptPath);

} // namespace endo
