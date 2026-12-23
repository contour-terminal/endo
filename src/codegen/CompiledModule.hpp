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

/// What one expression among the arguments of a stage gives.
enum class ArgumentForm : uint8_t
{
    Text,    ///< One argument, a `str`.
    Texts,   ///< Any number of arguments, a `list<str>`.
    Pattern, ///< One argument for each file that matches it, a `str`.
};

/// What the first stage of a `command` reads.
enum class InputSource : uint8_t
{
    Inherited, ///< The standard input of endo.
    Operand,   ///< A `str` that the program computed.
};

/// What is constant in a stage of a `command`.
struct StageDescription
{
    std::optional<std::string> builtin;             ///< The built-in command; nothing for a program.
    std::vector<ArgumentForm> arguments;            ///< One for each expression.
    std::vector<typedtree::RedirectKind> redirects; ///< In the order they apply.
};

/// What is constant in a `command`. The rest are its operands, which generated code passes in the order of
/// typedtree::operandsOf(): the values of the variables, the input, and for each stage the name of the
/// program, the arguments and the targets of the redirects.
struct CommandDescription
{
    typedtree::CommandMode mode {};       ///< Where the output goes.
    std::vector<std::string> variables;   ///< The names of the variables.
    InputSource input {};                 ///< What the first stage reads.
    std::vector<StageDescription> stages; ///< One or more stages.
};

/// A file, or a command typed at the prompt, as a WebAssembly module.
struct CompiledModule
{
    std::string name;                         ///< The module's name; empty for a script and a prompt command.
    std::string file;                         ///< The file name, for messages.
    std::vector<std::string> imports;         ///< The modules it imports, in the order of its import lines.
    std::vector<std::byte> bytes;             ///< The module.
    std::vector<SourcePosition> positions;    ///< By function and instruction; some have none.
    std::vector<LocalName> localNames;        ///< Invented locals are left out.
    std::vector<typedtree::Mark> marks;       ///< By number, for failure messages.
    std::vector<CommandDescription> commands; ///< By the number that a program runs them with.
};

/// Whose fault an error of the compiler is. None is that of the user, whose program was checked before.
enum class CompileErrorKind : uint8_t
{
    Defect,       ///< The tree is wrong, or the compiler is.
    NotSupported, ///< A later version of the compiler will accept the tree.
};

/// Why a tree was not compiled.
struct CompileError
{
    std::string message;                              ///< The reason.
    std::optional<typedtree::SourceRange> range;      ///< The place, if it is about one.
    CompileErrorKind kind = CompileErrorKind::Defect; ///< Whose fault it is.
};

} // namespace endo::codegen
