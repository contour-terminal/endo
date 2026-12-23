// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <optional>
#include <span>
#include <string_view>

namespace endo::platform
{

/// A signal and what this system calls it.
struct NamedSignal
{
    int number = 0;        ///< Its number, which differs between systems, as that of `USR1` does.
    std::string_view name; ///< Its name without `SIG`.
};

/// @return The signals that commands know by name, sorted by number.
[[nodiscard]] std::span<NamedSignal const> namedSignals();

/// @param name A name with or without `SIG` in front, in upper case.
/// @return The number of the signal, or nothing if no signal in namedSignals() has this name.
[[nodiscard]] std::optional<int> signalNumber(std::string_view name);

} // namespace endo::platform
