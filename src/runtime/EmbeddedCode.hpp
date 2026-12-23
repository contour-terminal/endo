// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>

namespace endo::runtime
{

/// Where the machine code of a module comes from.
enum class CodeOrigin : uint8_t
{
    Embedded, ///< It was made when endo was built, and is part of endo.
    MadeNow,  ///< It was compiled, or prepared for the interpreter, in this process.
};

/// Loads machine code that is part of endo.
/// @param engine The engine that is to run it.
/// @param object What precompile() made of a module when endo was built; may be empty.
/// @return The module; nothing if there is no such code, or none that fits the engine and this machine.
[[nodiscard]] std::optional<isoline::api::Module> loadEmbedded(isoline::api::Engine const& engine,
                                                               std::span<std::byte const> object);

} // namespace endo::runtime
