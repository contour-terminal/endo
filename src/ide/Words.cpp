// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>

#include <ide/Words.hpp>

namespace endo::ide
{

namespace
{
    using enum WordKind;

    constexpr auto Words = std::to_array<WordInfo>({
        { .text = "and", .kind = Keyword, .meaning = "Joins several definitions of one `let rec`." },
        { .text = "as", .kind = Keyword, .meaning = "Names the whole value that a pattern matches." },
        { .text = "assert", .kind = Keyword, .meaning = "States what has to be proven." },
        { .text = "assume", .kind = Keyword, .meaning = "States what is taken as true without a proof." },
        { .text = "break", .kind = Keyword, .meaning = "Leaves the loop around it." },
        { .text = "continue", .kind = Keyword, .meaning = "Goes on with the next round of the loop." },
        { .text = "do", .kind = Keyword, .meaning = "Starts the body of a loop." },
        { .text = "elif", .kind = Keyword, .meaning = "Another condition of an `if`." },
        { .text = "else", .kind = Keyword, .meaning = "What an `if` does when no condition holds." },
        { .text = "ensures",
          .kind = Keyword,
          .meaning = "States what holds for the `result` of a function." },
        { .text = "export", .kind = Keyword, .meaning = "`let export` also sets an environment variable." },
        { .text = "false", .kind = Keyword, .meaning = "The truth value that does not hold." },
        { .text = "finally", .kind = Keyword, .meaning = "What a `try` runs at its end in any case." },
        { .text = "for", .kind = Keyword, .meaning = "Runs a body for each element of a list or sequence." },
        { .text = "fun", .kind = Keyword, .meaning = "A function without a name: `fun x -> x + 1`." },
        { .text = "gc", .kind = Keyword, .meaning = "`gc type`: values of the type can reach themselves." },
        { .text = "if", .kind = Keyword, .meaning = "Chooses by a condition: `if a then b else c`." },
        { .text = "import", .kind = Keyword, .meaning = "Makes a module known: `import Tools`." },
        { .text = "in",
          .kind = Keyword,
          .meaning = "Ends the definition of a `let` in an expression, or names the source of a `for`." },
        { .text = "invariant", .kind = Keyword, .meaning = "States what holds in each round of a loop." },
        { .text = "lazy", .kind = Keyword, .meaning = "Computes a value when it is first needed." },
        { .text = "let", .kind = Keyword, .meaning = "Defines a value or function: `let add a b = a + b`." },
        { .text = "manual",
          .kind = Keyword,
          .meaning = "`let manual`: the program closes the value itself." },
        { .text = "match",
          .kind = Keyword,
          .meaning = "Chooses by the form of a value: `match x with | ...`." },
        { .text = "module", .kind = Keyword, .meaning = "Groups definitions under a name." },
        { .text = "mut", .kind = Keyword, .meaning = "`let mut`: the name can be assigned to with `<-`." },
        { .text = "of", .kind = Keyword, .meaning = "Says what a case of a union holds." },
        { .text = "open",
          .kind = Keyword,
          .meaning = "Makes the names of a module usable without its name." },
        { .text = "private", .kind = Keyword, .meaning = "`let private`: other files cannot use the name." },
        { .text = "rec", .kind = Keyword, .meaning = "`let rec`: the definition can use itself." },
        { .text = "requires", .kind = Keyword, .meaning = "States what must hold for the arguments." },
        { .text = "seq",
          .kind = Keyword,
          .meaning = "A sequence whose elements are computed when asked for." },
        { .text = "then", .kind = Keyword, .meaning = "What an `if` does when its condition holds." },
        { .text = "true", .kind = Keyword, .meaning = "The truth value that holds." },
        { .text = "try", .kind = Keyword, .meaning = "Handles the errors that `?` passes on in its body." },
        { .text = "type", .kind = Keyword, .meaning = "Declares a record, a union or a name for a type." },
        { .text = "unreachable", .kind = Keyword, .meaning = "Marks a place that is never reached." },
        { .text = "use",
          .kind = Keyword,
          .meaning = "`let use`: the value is closed at the end of its block." },
        { .text = "uses", .kind = Keyword, .meaning = "Lists the effects of a function." },
        { .text = "when", .kind = Keyword, .meaning = "A condition behind a pattern." },
        { .text = "where", .kind = Keyword, .meaning = "States what holds for each value of a type." },
        { .text = "while", .kind = Keyword, .meaning = "Runs a body as long as a condition holds." },
        { .text = "with",
          .kind = Keyword,
          .meaning = "Starts the cases of a `match` or `try`, or changed fields." },
        { .text = "yield", .kind = Keyword, .meaning = "Gives the next element of a `seq`." },
        { .text = "|>", .kind = Operator, .meaning = "Passes a value to a function: `x |> f` is `f x`." },
        { .text = ">>", .kind = Operator, .meaning = "Joins two functions: `(f >> g) x` is `g (f x)`." },
        { .text = "<<", .kind = Operator, .meaning = "Joins two functions: `(f << g) x` is `f (g x)`." },
        { .text = "<-", .kind = Operator, .meaning = "Assigns to a `let mut` or a property." },
        { .text = "->", .kind = Operator, .meaning = "Stands in front of the result of a function or case." },
        { .text = "::", .kind = Operator, .meaning = "Puts an element in front of a list." },
        { .text = "@", .kind = Operator, .meaning = "Joins two lists." },
        { .text = "?",
          .kind = Operator,
          .meaning = "Gives the value of a result, or leaves with its error." },
        { .text = "?.",
          .kind = Operator,
          .meaning = "Reads a field if there is a value, or else gives `None`." },
        { .text = "?|",
          .kind = Operator,
          .meaning = "Gives the value, or what stands behind it if there is none." },
        { .text = "**", .kind = Operator, .meaning = "Raises to a power." },
        { .text = "&", .kind = Operator, .meaning = "Runs a command: `& git status`." },
    });
} // namespace

std::span<WordInfo const> words() noexcept
{
    return Words;
}

WordInfo const* findWord(std::string_view text) noexcept
{
    auto const all = words();
    auto const found = std::ranges::find(all, text, &WordInfo::text);
    return found == all.end() ? nullptr : &*found;
}

} // namespace endo::ide
