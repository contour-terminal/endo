// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

namespace endo::codegen
{

/// What an instruction does for the place in the source that it stands for. A debugger stops where work
/// begins.
enum class InstructionRole : uint8_t
{
    Added, ///< Nothing that is written there: it counts for Ctrl-C, converts or stores a value, and the like.
    Operand, ///< It only gets a value that is there already: a literal, a variable or a function.
    Work,    ///< What is written there.
};

} // namespace endo::codegen
