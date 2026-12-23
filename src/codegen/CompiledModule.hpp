// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <typedtree/Tree.hpp>

/// What the compiler hands to the session that runs its modules.
namespace endo::codegen
{

/// The place in the source that an instruction was compiled from.
struct SourcePosition
{
    uint32_t function = 0;        ///< The index of the function.
    uint32_t instruction = 0;     ///< The number of the instruction within the function.
    typedtree::SourceRange range; ///< The place.
};

/// The name of a local in the source.
struct LocalName
{
    uint32_t function = 0; ///< The index of the function.
    uint32_t local = 0;    ///< The index of the local within the function.
    std::string name;      ///< Its name.
};

/// A file, or a command typed at the prompt, as a WebAssembly module.
struct CompiledModule
{
    std::string name;                      ///< The module's name; empty for a script and a prompt command.
    std::string file;                      ///< The file name, for messages.
    std::vector<std::string> imports;      ///< The modules it imports, in the order of its import lines.
    std::vector<std::byte> bytes;          ///< The module.
    std::vector<SourcePosition> positions; ///< By function and instruction; some have none.
    std::vector<LocalName> localNames;     ///< Invented locals are left out.
    std::vector<typedtree::Mark> marks;    ///< By number, for failure messages.
};

/// Why a tree was not compiled.
struct CompileError
{
    std::string message;                         ///< The reason.
    std::optional<typedtree::SourceRange> range; ///< The place, if it is about one.
};

} // namespace endo::codegen
