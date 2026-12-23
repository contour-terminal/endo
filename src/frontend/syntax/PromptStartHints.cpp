// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <format>

#include <frontend/syntax/PromptStartHints.hpp>
#include <frontend/syntax/ShellText.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// @return The first word of a part, with everything in its brackets.
    [[nodiscard]] std::string_view wordWithBrackets(Start const& start)
    {
        return start.text.substr(0, findOutside(start.text, [](auto rest) {
                                     return WordEnds.contains(rest.front()) && rest.front() != '(';
                                 }));
    }

    /// @return The calculation of a word with blanks around its operators.
    [[nodiscard]] std::string withSpaces(std::string_view word)
    {
        auto result = std::string {};
        while (!word.empty())
        {
            if (std::string_view { "([\"'" }.contains(word.front()))
                return result += word;
            auto const isOperator = !isNameByte(word.front()) && word.front() != '.';
            auto const found = isOperator ? operatorOf(word) : std::string_view {};
            result += found.empty() ? std::string { word.front() } : std::format(" {} ", found);
            word.remove_prefix(std::max(found.size(), std::size_t { 1 }));
        }
        return result;
    }
} // namespace

std::string divisionHint(Start const& start)
{
    return std::format("write {} for the value, or ./{} for the program",
                       shownCode(withSpaces(wordWithBrackets(start))),
                       shownCode(wordWithBrackets(start)));
}

std::string pipedValueHint(Start const& start)
{
    auto const behind = withoutBlanks(partOf(withoutBlanks(behindName(start))).substr(1));
    auto const receiver = stageOf(behind);
    return std::format("write {} <<< ({}){} to pass its text, or & {} to run the program",
                       receiver.empty() ? "…" : shownCode(receiver),
                       start.name,
                       shownCode(behind.substr(receiver.size())),
                       shownCode(partOf(start.text)));
}

std::string pipedFunctionHint(Start const& start)
{
    return std::format("write '|>' to pass its result to a function, or & {} to run the program",
                       shownCode(partOf(start.text)));
}

std::string equationHint(Start const& start)
{
    auto const value = shownCode(withoutBlanks(partOf(withoutBlanks(behindName(start))).substr(1)));
    return std::format("write let {0} = {1} for a new value, or {0} <- {1} to change it",
                       start.name,
                       value.empty() ? std::string_view { "…" } : value);
}

std::string programHint(Start const& start)
{
    return std::format("write & {} to run the program", shownCode(partOf(start.text)));
}

std::string calculationHint(Start const& start)
{
    return std::format(
        "{}, or {} for the value", programHint(start), shownCode(withSpaces(wordWithBrackets(start))));
}

std::string textHint(Start const& start)
{
    return std::format(
        "{}, or println {} to show the text", programHint(start), shownCode(leadingString(start.text)));
}

std::string envHint(Start const& start)
{
    return std::format("{}, or (env {}) for the variable of this name",
                       programHint(start),
                       shownCode(leadingString(behindWord(start))));
}

std::string execHint(Start const& start)
{
    auto const command = behindWord(start);
    return std::format("write & {}; exit to leave Endo afterwards, or exec {} [\"…\"] for the function",
                       shownCode(partOf(command)),
                       shownCode(leadingString(command)));
}

std::string listHint(Start const& start)
{
    return std::format("write {} |> … for the list, or (& {})? |> … for the text of the command",
                       findRow(ListCommands, start.word, &ListCommand::name)->call,
                       shownCode(stageOf(start.text)));
}

std::string functionHint(Start const& start)
{
    auto const stage = stageOf(start.text);
    auto const call = stage.substr(
        0, findOutside(stage, [](auto rest) { return rest.front() == '<' || rest.front() == '>'; }));
    return std::format("write ({}) to call the function, or & {} to run the command",
                       shownCode(call.substr(0, call.find_last_not_of(Blanks) + 1)),
                       shownCode(stageOf(start.text)));
}

} // namespace endo::frontend::syntax
