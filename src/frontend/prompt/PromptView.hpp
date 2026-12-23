// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/prompt/PromptTypes.hpp>

namespace endo::frontend
{

/// How a piece of a line is shown.
enum class HighlightKind : uint8_t
{
    Keyword,  ///< A word of the language, such as `let`.
    Number,   ///< A number, also with a unit.
    String,   ///< A string.
    Operator, ///< An operator.
    Variable, ///< A variable of the environment, or a value.
    Function, ///< A function.
    Command,  ///< The name of a program or built-in command.
    Option,   ///< An option of a command.
    Type,     ///< A type.
    Case,     ///< A case of a union.
    Comment,  ///< A comment.
    Error,    ///< Something that is wrong.
};

/// A piece of a line and how it is shown.
struct Highlight
{
    SourceRange range;     ///< Its place.
    HighlightKind kind {}; ///< How it is shown.
};

/// What fits at a place.
enum class CompletionPlace : uint8_t
{
    Program,  ///< The name of a program or built-in command.
    Argument, ///< An argument of a command.
    Path,     ///< A file or folder.
    Value,    ///< A value or function.
    Member,   ///< What stands behind a dot.
    Type,     ///< A type.
    Module,   ///< A module.
    Variable, ///< A variable of the environment.
    None,     ///< Nothing, as in a comment.
};

/// What a completion at one place has to know.
struct CompletionSpot
{
    CompletionPlace place {};           ///< What fits here.
    SourceRange replaced;               ///< What the completion replaces.
    std::string prefix;                 ///< The text in it, without quotes and backslashes.
    std::string command;                ///< For Argument: the program.
    std::vector<std::string> arguments; ///< For Argument: those in front, as far as they are plain text.
    std::string base;                   ///< For Member: the text in front of the dot.
};

/// A line while it is typed. Made by PromptFrontEnd::look(), on which it does not depend later. Can be moved.
class PromptView
{
  public:
    PromptView(PromptView&& other) noexcept;
    PromptView& operator=(PromptView&& other) noexcept;
    ~PromptView();

    /// @return What can be done with the line.
    [[nodiscard]] InputStatus status() const noexcept;

    /// @return What is wrong or suspicious; none if Incomplete.
    [[nodiscard]] std::span<Diagnostic const> diagnostics() const noexcept;

    /// @return How the line is shown, in order, without overlaps.
    [[nodiscard]] std::span<Highlight const> highlights() const noexcept;

    /// @param line The line of the cursor, from 1.
    /// @param column The column of the cursor, from 1.
    /// @return What a completion there has to know.
    [[nodiscard]] CompletionSpot completionAt(uint32_t line, uint32_t column) const;

  private:
    friend class PromptFrontEnd;
    struct Contents;

    explicit PromptView(std::unique_ptr<Contents> contents);

    std::unique_ptr<Contents> _contents; ///< Never null, but after a move.
};

} // namespace endo::frontend
