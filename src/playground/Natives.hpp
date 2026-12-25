// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <runtime/Descriptions.hpp>

/// The built-in functions of runtime/PureFunctions.hpp, for programs that the browser runs.
namespace endo::playground
{

/// A value as JavaScript passes it: a number itself, a `bool` as 0 or 1. For anything else, the number under
/// which JavaScript holds it, 0 for null.
using Cell = int64_t;

/// What a function returns. Only a text or a description has its bytes in `bytes`.
struct NativeResult
{
    Cell number = 0; ///< A number or a `bool`.
    std::string
        bytes; ///< A text; or the description of any other value, for the `decode` of the runtime module.
};

/// A function that JavaScript can call.
struct Native
{
    std::string_view name;                    ///< Its name in the catalogue.
    std::vector<runtime::Carrier> parameters; ///< What it is passed.
    /// Calls it. Throws std::bad_alloc or std::length_error if there is no room for the result, and
    /// runtime::ValueMisuse if a value has another type than it should have.
    std::function<NativeResult(std::span<Cell const>)> call;
    runtime::Passing passing {}; ///< How its result is passed.
    runtime::Carrier result {};  ///< What it is, if it is passed directly.
};

/// @return All of them.
[[nodiscard]] std::vector<Native> const& natives();

} // namespace endo::playground
