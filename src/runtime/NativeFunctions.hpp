// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <vector>

#include <runtime/HostFunctions.hpp>

/// @file NativeFunctions.hpp
/// The built-in functions of the catalogue (library/Natives.endoi) that are written in C++, as host
/// functions. A table in NativeFunctions.cpp lists them.
///
/// A program passes numbers, `bool` and `str` as they are, and every other value as its object. It gets
/// numbers, `bool` and `str` back as they are, the string as `(ref array)`. For any other result it gets a
/// description, from which `decode` in runtime.wat makes the value; see Values.hpp.

namespace endo::runtime
{

/// A native function.
struct NativeFunction
{
    std::string type;      ///< Its type in Endo, as the catalogue writes it, without its effects.
    HostFunction function; ///< The function; it has the name of the catalogue.
};

/// @return Those that only compute. Every session has them.
[[nodiscard]] std::vector<NativeFunction> pureFunctions();

/// @return Those for the prompt and its files: `Prompt.words` and `Prompt.expand`, which only the checker
///         writes, and `Shell.bind`, `Shell.unbind`, `Shell.resetBindings`, `Shell.loadEnvironment` and
///         `Shell.setUserVariable`, which do what the commands `bind`, `source-env` and `set-user-var` do.
///         Every session has them, but without HostServices::commands, or without a shell in these, they
///         return an `Error`.
[[nodiscard]] std::vector<NativeFunction> promptNatives();

/// @return What the runtime module needs to run functions on other threads. Every session has them.
[[nodiscard]] std::vector<HostFunction> threadFunctions();

/// @return What the runtime module needs for locks. Every session has them.
[[nodiscard]] std::vector<HostFunction> lockFunctions();

/// @return Those that need HostServices::library. Only a session with a library has them.
[[nodiscard]] std::vector<NativeFunction> systemFunctions();

} // namespace endo::runtime
