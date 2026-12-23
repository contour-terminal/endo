// SPDX-License-Identifier: Apache-2.0
#include <runtime/RuntimeModule.hpp>

// For a cross-compiled endo: endo-precompile compiles only for the machine it runs on.
std::span<std::byte const> endo::runtime::precompiledRuntimeModule() noexcept
{
    return {};
}
