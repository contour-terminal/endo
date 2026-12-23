// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <format>
#include <string>
#include <string_view>

/// The syntax of the strict language.
namespace endo::frontend::syntax
{

/// What a name can be used for at the start of a command. A case of a union counts as a value or, if it holds
/// something, as a function. So does a type whose name converts to it, as in `i64 x`.
enum class WordKind : uint8_t
{
    Unknown,          ///< Nothing of this name is in scope.
    Value,            ///< A value that is neither a list nor a function.
    List,             ///< A list.
    Function,         ///< A function with parameters.
    UnitFunction,     ///< A function `unit -> T`.
    VariadicFunction, ///< A function with `...rest`.
    Module,           ///< A module.
    Type,             ///< A type that is no function.
};

/// Who defines a name.
enum class WordOrigin : uint8_t
{
    Nobody,  ///< The name is Unknown, and only then.
    User,    ///< An earlier command, `init.endo` or a directory config.
    Library, ///< Endo itself.
};

/// Whether a name is a variable of the environment, too.
enum class WordExport : uint8_t
{
    No,
    Yes, ///< It was defined with `let export`.
};

/// What a name means.
struct WordMeaning
{
    WordKind kind {};       ///< What it can be used for.
    WordOrigin origin {};   ///< Who defines it.
    WordExport exported {}; ///< Whether `$name` is its value.
    /// Of a VariadicFunction: the number of its parameters in front of `...rest`.
    uint32_t fixedArguments {};
};

/// The names that the parser of the prompt has to know, since they decide what a line is.
class WordScope
{
  public:
    WordScope() = default;
    WordScope(WordScope const&) = default;
    WordScope& operator=(WordScope const&) = default;
    WordScope(WordScope&&) = default;
    WordScope& operator=(WordScope&&) = default;
    virtual ~WordScope() = default;

    /// @param name A name, with its module if it has one, as in `Text.trim`.
    /// @return What it means; `WordMeaning {}` if nothing of this name is in scope.
    [[nodiscard]] virtual WordMeaning meaningOf(std::string_view name) const = 0;

    /// @param name The name of a VariadicFunction.
    /// @return For one such as `let ll ...args = & ls -l ...args` what stands in front of the words, here
    ///         `& ls -l`; empty if the function does something else.
    [[nodiscard]] virtual std::string commandOf(std::string_view /*name*/) const { return {}; }

    /// @param name A name without dots.
    /// @return Why nobody but the library has this name although a definition of it was typed, as in "its
    ///         definition failed". Empty if there was none, or if the user has defined it otherwise.
    [[nodiscard]] virtual std::string_view whyUndefined([[maybe_unused]] std::string_view name) const
    {
        return {};
    }
};

/// @param name A name.
/// @param why What WordScope::whyUndefined() says about it.
/// @return The error for its use.
[[nodiscard]] inline std::string undefinedMessage(std::string_view name, std::string_view why)
{
    return std::format("'{}' is not defined, since {}", name, why);
}

} // namespace endo::frontend::syntax
