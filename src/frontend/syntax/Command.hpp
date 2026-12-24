// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <variant>
#include <vector>

#include <frontend/Diagnostic.hpp>

/// The part of the syntax tree that commands consist of. Nothing is expanded or looked up here: words are
/// kept as they are written, with what is special in them marked.
namespace endo::frontend::syntax
{

struct Expr;

/// An owned expression. Null only where the member's description says so.
using ExprPtr = std::unique_ptr<Expr>;

/// What a part of a word is.
enum class WordPartKind : uint8_t
{
    Text,         ///< Characters that stand for themselves.
    Home,         ///< `~` or `~user` at the start of the word, which stands for a home directory.
    Glob,         ///< `*`, `?` or `[…]`, which match the names of files.
    Braces,       ///< `{a,b}` or `{1..3}`, which make several words of one.
    Quoted,       ///< `"text"` or `'text'`, or at the prompt a character behind a `\`; nothing in it is
                  ///< special.
    Interpolated, ///< `$"…{expr}…"`, or `"…"` with expansions; nothing in its value is special.
    Expansion,    ///< Text that is known only when the command runs; `value` is an expression of type `str`.
};

/// Whether the characters of a part can match the names of files.
enum class FileMatching : uint8_t
{
    None,
    Possible, ///< In a glob, and in braces with one in them.
};

/// A part of a word. The parts of a word touch each other.
struct WordPart
{
    WordPartKind kind; ///< What it is.
    SourceRange range; ///< Where it stands, with its quotes.
    std::string text;  ///< What is written, for the user of a Home without the `~`.
                       ///< Empty for the kinds with a value.
    ExprPtr value;     ///< For Quoted a StringLit, for Interpolated an Interpolation, for Expansion any
                       ///< expression; null for the others.
    FileMatching matching = FileMatching::None; ///< Whether it can match files.

    static constexpr auto Children = std::tuple { &WordPart::value };
};

/// What an argument is.
enum class ArgumentKind : uint8_t
{
    Word,  ///< Words and strings. Globs and braces can make several arguments of it.
    Value, ///< `(expr)`, always exactly one argument.
    Splat, ///< `...list`, one argument for each element, as if the program had written it: also an option.
    Words, ///< `$NAME` or `$(command)` alone, only at the prompt: a list like a Splat, but the parser made
           ///< it. Its elements are data, never options.
};

/// An argument of a command, the name of its program, or the target of a redirect.
struct CommandArgument
{
    ArgumentKind kind;           ///< What it is.
    SourceRange range;           ///< Where it stands.
    std::vector<WordPart> parts; ///< The parts of a Word; none only after an error.
    ExprPtr value; ///< The expression of a Value, Splat or Words. That of a Value keeps its parentheses.

    static constexpr auto Children = std::tuple { &CommandArgument::parts, &CommandArgument::value };

    /// @return Whether its value is a list, so that it can be any number of arguments, also none.
    [[nodiscard]] bool isList() const noexcept
    {
        return kind == ArgumentKind::Splat || kind == ArgumentKind::Words;
    }

    /// @return Whether a part of it stands in quotes.
    [[nodiscard]] bool isQuoted() const noexcept
    {
        return std::ranges::any_of(parts, [](WordPart const& part) {
            return part.kind == WordPartKind::Quoted || part.kind == WordPartKind::Interpolated;
        });
    }
};

/// The words behind a function with `...rest` that is called like a command, as a value of type `list<str>`.
/// They mean what they mean as arguments of a command. Only the parser of the prompt makes it.
struct WordList
{
    std::vector<CommandArgument> words; ///< The words, at least one.

    static constexpr auto Children = std::tuple { &WordList::words };
};

/// The ways to redirect input and output.
enum class RedirectKind : uint8_t
{
    Input,          ///< `< file`
    Output,         ///< `> file`
    AppendOutput,   ///< `>> file`
    Errors,         ///< `2> file`
    AppendErrors,   ///< `2>> file`
    Both,           ///< `&> file`
    AppendBoth,     ///< `&>> file`
    ErrorsToOutput, ///< `2>&1`
    OutputToErrors, ///< `>&2` or `1>&2`, only at the prompt
    HereText        ///< `<<` or `<<<`; the parser moves its text to CommandExpr::input, so no tree has it.
};

/// A redirect of a program.
struct Redirect
{
    RedirectKind kind;                     ///< What it does.
    SourceRange range;                     ///< Where it stands, with its target.
    std::optional<CommandArgument> target; ///< The file; none for `2>&1` and `>&2`.

    static constexpr auto Children = std::tuple { &Redirect::target };
};

/// How the name of a program is written. This decides what it can mean.
enum class ProgramKind : uint8_t
{
    Name,   ///< A bare name: a built-in command, or else an external program.
    Path,   ///< With a slash, backslash or `~`: an external program.
    Quoted, ///< At least partly in quotes, or text that is known only when it runs: an external program.
};

/// A program and its arguments.
struct ProgramStage
{
    SourceRange range;                      ///< Where it stands.
    ProgramKind kind;                       ///< How the name is written.
    CommandArgument program;                ///< The name; always a Word.
    std::vector<CommandArgument> arguments; ///< In the order in which they are written.
    std::vector<Redirect> redirects;        ///< The same; they can stand between arguments.

    static constexpr auto Children =
        std::tuple { &ProgramStage::program, &ProgramStage::arguments, &ProgramStage::redirects };
};

/// `(expr)` behind a `|`: a function that takes the output of the stage before it.
struct FunctionStage
{
    SourceRange range; ///< Where it stands.
    ExprPtr function;  ///< The function, with its parentheses.

    static constexpr auto Children = std::tuple { &FunctionStage::function };
};

/// A stage of a pipeline.
using Stage = std::variant<ProgramStage, FunctionStage>;

/// `NAME = value` in the braces behind the `&`.
struct EnvBinding
{
    SourceRange range; ///< Where it stands.
    std::string name;  ///< The variable.
    ExprPtr value;     ///< Its value.

    static constexpr auto Children = std::tuple { &EnvBinding::value };
};

/// Whether the shell waits for a command.
enum class JobPlacement : uint8_t
{
    Foreground,
    Background, ///< With a `&` at its end, only at the prompt. It has no FunctionStage.
};

/// `& { NAME = value } program arguments | …`. If a Paren stands around it, the output is captured.
struct CommandExpr
{
    JobPlacement placement {};   ///< Whether the shell waits for it.
    std::vector<EnvBinding> env; ///< Variables for the external programs in it.
    ExprPtr input;               ///< What the first stage reads, a `str`; null if there is nothing.
    std::vector<Stage> stages;   ///< At least one; the first is a ProgramStage.

    static constexpr auto Children =
        std::tuple { &CommandExpr::env, &CommandExpr::input, &CommandExpr::stages };
};

} // namespace endo::frontend::syntax
