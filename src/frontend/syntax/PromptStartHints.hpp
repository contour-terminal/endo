// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <string>
#include <string_view>

#include <frontend/syntax/PromptOperand.hpp>
#include <frontend/syntax/PromptText.hpp>
#include <frontend/syntax/WordScope.hpp>

/// The start of a part of a line, and the hints for one that can be read in two ways. Only for
/// PromptStart.cpp.
namespace endo::frontend::syntax
{

/// The start of a part, read once for all rules.
struct Start
{
    std::string_view text;   ///< The line from the start of the part on.
    WordScope const& scope;  ///< The names in scope.
    std::string_view word;   ///< Its first word.
    std::string_view simple; ///< The name without dots at its start.
    std::string_view name;   ///< The longest name in scope at its start; empty if there is none.
    WordMeaning meaning;     ///< What `name` means.
};

/// @param text The line from the start of the part on, without blanks in front.
/// @param scope The names in scope; has to outlive the result.
/// @return What all rules need to know.
[[nodiscard]] inline Start readStart(std::string_view text, WordScope const& scope)
{
    auto const [name, meaning] = longestName(text, scope);
    return { .text = text,
             .scope = scope,
             .word = wordOf(text),
             .simple = simpleName(text),
             .name = name,
             .meaning = meaning };
}

/// @return What stands behind the name in scope, with blanks in front.
[[nodiscard]] inline std::string_view behindName(Start const& start) noexcept
{
    return start.text.substr(start.name.size());
}

/// @return Whether the first word is exactly this one.
[[nodiscard]] inline bool hasWord(Start const& start, std::string_view word) noexcept
{
    return start.word == word;
}

/// @return What stands behind the first word, without blanks in front.
[[nodiscard]] inline std::string_view behindWord(Start const& start) noexcept
{
    return withoutBlanks(start.text.substr(start.word.size()));
}

/// @return The string that a part starts with; empty if it starts with something else.
[[nodiscard]] inline std::string_view leadingString(std::string_view text) noexcept
{
    return startsWithString(text) ? text.substr(0, stringLength(text)) : std::string_view {};
}

/// The built-in commands with a function of the same name that gives a list.
struct ListCommand
{
    std::string_view name; ///< The name.
    std::string_view call; ///< The function, called without a choice of the user.
    std::string_view list; ///< The same as an expression that gives the list.
    bool takesFolder {};   ///< Whether the function has the first argument of the command, too.
    bool canFail {};       ///< Whether it gives a `result`.
};

inline constexpr auto ListCommands = std::to_array<ListCommand>({
    { .name = "ls", .call = "ls \".\"", .list = "(ls \".\")?", .takesFolder = true, .canFail = true },
    { .name = "ps", .call = "ps ()", .list = "ps ()", .takesFolder = false, .canFail = false },
});

/// @return How to write each reading of `a/b`: the division and the path.
[[nodiscard]] std::string divisionHint(Start const& start);

/// @return How to write each reading of `x | cmd` with a value.
[[nodiscard]] std::string pipedValueHint(Start const& start);

/// @return How to write each reading of `f | cmd` with a function.
[[nodiscard]] std::string pipedFunctionHint(Start const& start);

/// @return How to write each reading of `x = 3`.
[[nodiscard]] std::string equationHint(Start const& start);

/// @return How to write each reading of a value in front of what looks like arguments.
[[nodiscard]] std::string programHint(Start const& start);

/// @return How to write the module of `import lower` or `import "Text.endo"`, and the program `import`.
[[nodiscard]] std::string importHint(Start const& start);

/// @return How to write each reading of `gcc-13 a.c` with a value `gcc`.
[[nodiscard]] std::string calculationHint(Start const& start);

/// @return How to write each reading of a string that can be the path of a program.
[[nodiscard]] std::string textHint(Start const& start);

/// @return How to write each reading of `env "/bin/zsh"`.
[[nodiscard]] std::string envHint(Start const& start);

/// @return How to write each reading of `exec "$SHELL"`.
[[nodiscard]] std::string execHint(Start const& start);

/// @return How to write each reading of `ls -a |> …`.
[[nodiscard]] std::string listHint(Start const& start);

/// @return How to write a text to the file in `println "a" > log.txt`, and how to run a program.
[[nodiscard]] std::string fileHint(Start const& start);

/// What `>` or `>>` and the name of a file look like behind a call.
struct FileTarget
{
    std::string_view arrow; ///< `>` or `>>`; empty if there is none.
    std::string_view file;  ///< The word behind it.
};

/// @return The file that a part seems to be written to.
[[nodiscard]] FileTarget fileTargetOf(Start const& start);

/// @return How to write each reading of `sort xs` with a list.
[[nodiscard]] std::string functionHint(Start const& start);

} // namespace endo::frontend::syntax
