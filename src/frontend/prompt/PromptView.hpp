// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <memory>
#include <span>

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

  private:
    friend class PromptFrontEnd;
    struct Contents;

    explicit PromptView(std::unique_ptr<Contents> contents);

    std::unique_ptr<Contents> _contents; ///< Never null, but after a move.
};

} // namespace endo::frontend
