// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace endo::runtime::natives
{

/// The values at a path in a JSON text, as text.
///
/// A text is given without quotes, a whole number digit by digit as written, any other number as floatText()
/// shows it. Objects and arrays are left out. If an object has a name twice, the last one counts.
/// @param path Made of `.name`, `[]` for all elements and `[2]` for one, as in `.items[].name`.
/// @param json The JSON text, which may be nested as deeply as memory allows.
/// @return The values in the order of the JSON, or why the path or the text is wrong.
[[nodiscard]] std::expected<std::vector<std::string>, std::string> jsonQuery(std::string_view path,
                                                                             std::string_view json);

} // namespace endo::runtime::natives
