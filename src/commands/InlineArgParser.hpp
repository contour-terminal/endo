// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file InlineArgParser.hpp
/// @brief Shared POSIX-style argument parser for inline builtin commands.

#include <cstddef>
#include <ctime>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <commands/Table.hpp>

namespace endo::commands
{

/// @brief Result of parsing args for an inline builtin.
struct ParsedInlineArgs
{
    bool helpRequested = false; ///< -h or --help was given

    /// @brief Parsed flag entries. The key is the canonical short flag (e.g., "-r")
    /// or long flag if no short form exists. The value is the flag's argument
    /// (empty string_view for boolean flags).
    std::vector<std::pair<std::string_view, std::string>> flags;

    /// @brief Non-flag positional arguments.
    std::vector<CommandWord> positionalArgs;

    /// @brief Index into positionalArgs at which the `--` end-of-options marker appeared.
    ///
    /// Entries from this index on were protected by the marker, so a leading `-` there is
    /// part of a genuine operand rather than a mistyped flag. Empty when no `--` was given.
    /// Callers that reject unrecognised flags need this: parseInlineArgs() demotes an
    /// unknown flag to a positional, and without the marker's position there is no way to
    /// tell that from an operand the user deliberately protected.
    std::optional<size_t> endOfOptionsAt;

    /// @brief Check whether a boolean flag was given.
    [[nodiscard]] bool hasFlag(std::string_view flag) const;

    /// @brief Get the value of a value-taking flag, or std::nullopt if not given.
    [[nodiscard]] std::optional<std::string_view> getFlagValue(std::string_view flag) const;
};

/// @brief Parses args according to option definitions.
///
/// Handles: combined short flags (-rfv), --flag=value, -h/--help,
/// end-of-options (--), and value-taking flags (-n NUM).
/// Skips args[0] (the command name).
///
/// @param args The full argument array including command name at index 0.
/// @param options The option definitions from the command descriptor.
/// @return The parsed result; caller checks helpRequested first.
[[nodiscard]] ParsedInlineArgs parseInlineArgs(std::span<CommandWord const> args,
                                               std::span<InlineOptionDef const> options);

/// @brief Finds the first word that a command does not know, by its row in the table.
/// @param command The command; its `systemProgram` must be set.
/// @param words Its arguments, without its name.
/// @return The word, or std::nullopt if it knows all of them. It can also be the value of an option.
[[nodiscard]] std::optional<std::string_view> findUnknownWord(CommandDescription const& command,
                                                              std::span<CommandWord const> words);

/// @brief Reads a number that takes up all of @p text.
/// @param text Its digits, with a `-` in front if it is negative.
/// @return The number, or std::nullopt if the text is anything else.
[[nodiscard]] std::optional<int> parseNumber(std::string_view text) noexcept;

/// @brief Reads how many lines `head` and `tail` are to output.
/// @param text The value of `-n`.
/// @return The number, or std::nullopt if the text is anything but digits.
[[nodiscard]] std::optional<std::size_t> parseLineCount(std::string_view text) noexcept;

/// @brief Reads the field by which `sort` compares.
/// @param text The value of `-k`: `2`, or `2,2`, which is the same here.
/// @return The number of the field, or std::nullopt for anything else, such as `2n` or `1,3`.
[[nodiscard]] std::optional<int> parseSortKey(std::string_view text) noexcept;

/// @brief Reads a point in time.
/// @param text The value of `date -d`: `@` and the seconds since 1970.
/// @return The time, or std::nullopt for anything else.
[[nodiscard]] std::optional<std::time_t> parseEpoch(std::string_view text) noexcept;

/// @brief Takes the first of the remaining arguments.
/// @param rest The remaining arguments, at least one.
/// @return The argument. It is no longer in @p rest.
[[nodiscard]] CommandWord const& takeNext(std::span<CommandWord const>& rest);

/// @brief Tells whether an argument is made of short options, such as `-rn`.
/// @param argument The argument.
/// @return Whether it has at least one letter after a single dash.
[[nodiscard]] bool isShortOptions(CommandWord const& argument) noexcept;

/// A word from a value that the program of the system must not get.
struct WordNotPassedOn
{
    CommandWord const* word = nullptr; ///< The word.
    std::string_view would;            ///< SystemProgram::operandsWould if it is an operand that does that,
                                       ///< empty if the program would read it as syntax.
};

/// @param command A command whose place a program of the system takes.
/// @param words Its words, without the name.
/// @return The first word that the program must not get, or nothing if it can have all of them.
[[nodiscard]] std::optional<WordNotPassedOn> findWordNotPassedOn(CommandDescription const& command,
                                                                 std::span<CommandWord const> words);

/// @brief Tells whether the program of the system is to run instead of a command, if there is one.
/// @param command The command.
/// @param words Its arguments, without its name.
/// @return Whether it can take over and the command does not know all of the written words. Words from values
/// do not decide that, since to the command they are never options.
[[nodiscard]] bool wantsSystemProgram(CommandDescription const& command, std::span<CommandWord const> words);

/// @brief What a command says about a word that it does not know, if a program of the system has its name.
/// Many users mean the program then.
/// @param command The command's name.
/// @param word The word.
/// @return The message, which begins with the name.
[[nodiscard]] std::string unknownWordMessage(std::string_view command, std::string_view word);

/// @brief Reads the arguments of a command that knows no option but `-h` and `--help`.
/// @param arguments The command's name, then its arguments.
/// @return Its operands, or std::nullopt if help is wanted.
[[nodiscard]] std::optional<std::vector<CommandWord>> operandsUnlessHelp(
    std::span<CommandWord const> arguments);

} // namespace endo::commands
