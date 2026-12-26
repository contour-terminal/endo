// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <codegen/DebugTables.hpp>
#include <codegen/InstructionRole.hpp>
#include <runtime/ValueDisplay.hpp>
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
    InstructionRole role {};      ///< What it does for it.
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
    Text,      ///< One argument, a `str`.
    Texts,     ///< Any number of arguments, a `list<str>`.
    Pattern,   ///< One argument for each file that matches it, a `str`.
    Data,      ///< One argument, a `str` from `Command.data`, so never an option.
    DataTexts, ///< Any number of them, a `list<str>` from `Command.dataWords`.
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
    typedtree::CommandMode mode {};           ///< Where the output goes.
    typedtree::CommandPlacement placement {}; ///< Whether the program waits for it.
    std::vector<std::string> variables;       ///< The names of the variables.
    InputSource input {};                     ///< What the first stage reads.
    std::vector<StageDescription> stages;     ///< One or more stages.
};

/// What is constant in a table that a prompt command shows.
struct TableDescription
{
    std::vector<runtime::TableColumn> columns; ///< At least one.
    bool hasFiles = false;                     ///< Whether its rows are values of the type `FileInfo`.
};

/// A top-level binding of a session, as far as it matters to what counts once the session has ended.
struct SessionBinding
{
    /// What the binding is.
    enum class Kind : uint8_t
    {
        Value,    ///< Counts if it got its value.
        Function, ///< Counts if every value before it got its value.
    };

    Kind kind {};            ///< What it is.
    bool isExported = false; ///< Whether later sessions can import it.
};

/// The name that a module exports the function as that closes what outlives its session. No name in the
/// source has a `#`.
inline constexpr auto SessionCleanupName = std::string_view { "main#cleanup" };

/// What a session with counted values exports a function as that lets go of what a value holds.
/// @param exported What the value itself is exported as.
/// @return The name.
[[nodiscard]] inline std::string releaseNameOf(std::string_view exported)
{
    // No name in the source has a `#`.
    return "#release:" + std::string { exported };
}

/// @param name What typedtree::exportNamesOf() says of a value or function.
/// @return What a module exports it as; a function has other forms besides. `main` is what the program of a
///         module is exported as.
[[nodiscard]] inline std::string plainExportName(std::string_view name)
{
    return name == "main" ? "main#plain" : std::string { name };
}

/// What only a session has: a tree that later sessions can import from.
struct SessionParts
{
    std::vector<SessionBinding> bindings; ///< By number.
    /// What the module exports the values as that end with the session, as far as they hold memory.
    std::vector<std::string> endingValues;
    /// What the module exports the values as that outlive the session and have to be closed. If there are
    /// any, it also exports a function that closes them, as SessionCleanupName.
    std::vector<std::string> closedLater;
};

/// A file, or a command typed at the prompt, as a WebAssembly module.
struct CompiledModule
{
    std::string name; ///< The name to import it by; empty for a script.
    std::string file; ///< The file name, for messages.
    /// The modules it imports: those of the library, then the others by import line.
    std::vector<std::string> imports;
    std::vector<std::byte> bytes;             ///< The module.
    std::vector<SourcePosition> positions;    ///< By function and instruction; some have none.
    std::vector<LocalName> localNames;        ///< Invented locals are left out.
    std::vector<typedtree::Mark> marks;       ///< By number, for failure messages.
    std::vector<CommandDescription> commands; ///< By the number that a program runs them with.
    std::vector<TableDescription> tables;     ///< By the number that a program shows them with.
    std::optional<SessionParts> session;      ///< Nothing for all but a session with a name.
    bool usesThreads = false;                 ///< Whether functions of it go to other threads.
    DebugTables debug = {};                   ///< The variables, for a debugger. The library has none.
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
