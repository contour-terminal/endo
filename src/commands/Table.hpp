// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file Table.hpp
/// @brief The built-in commands: name, options, help and function of each.
///
/// The only source. Adding a command takes one row in Table.cpp and one function. The shell builds its own
/// table from this one, and from that its completion and the entries for the language server.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <commands/CommandWord.hpp>
#include <commands/Context.hpp>

namespace endo::commands
{

/// Runs a command.
/// @param context What the command works with.
/// @param arguments The command's name first, then its arguments.
/// @return The exit code.
using Command = int (*)(Context& context, std::span<CommandWord const> arguments);

/// An option of a command.
struct InlineOptionDef
{
    std::string_view shortFlag;   ///< e.g., "-r" (empty if none)
    std::string_view longFlag;    ///< e.g., "--recursive" (empty if none)
    std::string_view description; ///< Help text for this option
    bool takesValue = false;      ///< Whether this flag consumes the next arg as its value
    /// Whether the command knows a value, for the program of the system; null if it knows all of them.
    bool (*knowsValue)(std::string_view value) = nullptr;
};

/// Completion of a command's positional arguments by a query.
///
/// When queryTag is non-empty, the generated completion spec resolves
/// positional-argument candidates through a CommandQueryProvider at completion
/// time (e.g. live process names) instead of file paths.
struct InlinePositionalQuery
{
    std::string_view queryTag;         ///< e.g., "process-names" (empty: no dynamic query)
    std::string_view description;      ///< Help text for the positional argument
    bool repeatable = false;           ///< Whether the positional argument repeats
    std::string_view overrideFlag;     ///< Option that switches the query tag (e.g., "-f")
    std::string_view overrideQueryTag; ///< Query tag used while overrideFlag is present
};

/// Says that the program of the system with the name of a command takes over if the command does not know one
/// of its words, and which words it knows. All its options have to be in the table, unless it has `refuses`.
struct SystemProgram
{
    /// Where words that are not options can stand.
    enum class Operands : std::uint8_t
    {
        Anywhere,    ///< Also in front of options.
        BehindFirst, ///< Behind the first one, everything is an operand.
        None,        ///< The command takes none, so it does not know any.
    };

    /// What `-h` means to the command. All know `--help`.
    enum class ShortHelp : std::uint8_t
    {
        Known,
        Unknown,
    };

    /// What a value in the word of its option is to the command, as in `-r5` and `--range=5..7`.
    enum class ValueInWord : std::uint8_t
    {
        Unknown,
        Known, ///< It can still refuse it, and says why.
    };

    /// What the program makes of a word that is no option by its `-`.
    enum class PlainWords : std::uint8_t
    {
        Operands,
        Options, ///< As `aux` is for `ps`.
    };

    Operands operands = Operands::Anywhere;
    ShortHelp shortHelp = ShortHelp::Known;
    ValueInWord valueInWord = ValueInWord::Unknown;

    // A program of the system takes each word for what it reads as. So it is not given a word from a value
    // that it would read as anything but a text, which is what these say.

    std::string_view dataBeginnings = "-"; ///< It reads a word that begins with one of these as an option.
    std::string_view dataSigns;            ///< It reads a word that is one of these as a part of its syntax.
    PlainWords plainWords = PlainWords::Operands;

    /// Set if an operand makes the program do something, whatever it looks like: then it gets no word from a
    /// value, but as the value of an option in the command's table. It says what would happen, for a message.
    std::string_view operandsWould;

    /// For a command with a parser of its own, which decides alone: whether it refuses these words, which
    /// come without the name. Null for all others.
    bool (*refuses)(std::span<CommandWord const> words) = nullptr;
};

/// All there is to know about a command.
struct CommandDescription
{
    std::string_view name;                      ///< Command name (e.g., "head")
    std::string_view briefDescription;          ///< One-line (e.g., "Output first lines of files")
    std::string_view usageLine;                 ///< e.g., "head [OPTIONS] [FILE...]"
    std::span<InlineOptionDef const> options;   ///< Flag/option definitions
    InlinePositionalQuery positionalQuery = {}; ///< Dynamic-query completion for positional args
    Command run = nullptr;                      ///< The command itself; null if the shell implements it.
    bool acceptsFileArgs = false;               ///< Whether positional args are file paths
    bool fileArgsRepeatable = false;            ///< Whether multiple file args are accepted
    /// Whether the command runs a program in a child process (e.g. `timeout`). Such a command
    /// forwards an environment block (`& { NAME = value } cmd`) to that program; all others run
    /// entirely inside endo, where the block cannot reach.
    bool spawnsChild = false;
    /// For such a command: what it runs. It gets the arguments without the name, and gives the last of them,
    /// from the name of the program on; none if it runs nothing. Null for all others.
    std::vector<CommandWord> (*programOf)(std::span<CommandWord const> arguments) = nullptr;
    /// Whether the command changes something of the process it runs in, as `cd` does. It has no effect in a
    /// process of its own, so it never gets one.
    bool changesProcess = false;
    /// When a program of the system takes over in a pipeline. Never for a command that changes files or ends
    /// processes: who does that must not depend on an option.
    std::optional<SystemProgram> systemProgram = std::nullopt;
};

/// @return All commands of this library, sorted by name.
[[nodiscard]] std::span<CommandDescription const> commandTable() noexcept;

/// @param name The name of a command.
/// @return Its row in commandTable(), or null if this library has no such command.
[[nodiscard]] CommandDescription const* findCommand(std::string_view name) noexcept;

/// Runs a command. Whoever runs one uses this and not `run`, whose exit code does not tell that it was asked
/// to end while it wrote.
/// @param command The command, which must not be one of the shell's own.
/// @param context What it works with.
/// @param arguments The command's name first, then its arguments.
/// @return The exit code; 130 if it was asked to end.
[[nodiscard]] int runCommand(CommandDescription const& command,
                             Context& context,
                             std::span<CommandWord const> arguments);

/// Generates markdown help text from a command's description.
/// @param description The command.
/// @return The text.
[[nodiscard]] std::string generateInlineHelp(CommandDescription const& description);

} // namespace endo::commands
