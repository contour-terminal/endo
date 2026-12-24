// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <ranges>
#include <string>
#include <string_view>

#include <frontend/catalogue/BuiltinCommands.hpp>
#include <frontend/syntax/DroppedSyntax.hpp>
#include <frontend/syntax/PromptText.hpp>
#include <frontend/syntax/ShellText.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

namespace
{
    constexpr auto BracketHint =
        std::string_view { R"(write test … for the program, or an expression such as File.exists "x")" };

    /// An entry, with what has to hold besides its start.
    struct DroppedRow
    {
        DroppedSyntax entry;                                     ///< What is reported.
        bool (*matches)(std::string_view text) = nullptr;        ///< Null if the start is enough.
        std::string (*subject)(std::string_view text) = nullptr; ///< What `{}` stands for; null if nothing.
    };

    /// @return Whether the text at a place starts with a word, which a blank or the end follows.
    [[nodiscard]] bool startsWithWord(std::string_view text, std::string_view word) noexcept
    {
        return text.starts_with(word) && startsWithBlank(text.substr(word.size()));
    }

    /// @return The number of bytes of `text` in front of the first place, outside of strings and brackets,
    ///         where `matches` holds in the part; the size of the part if there is none.
    template <typename Predicate>
    [[nodiscard]] std::size_t findInPart(std::string_view text, Predicate const& matches)
    {
        return findOutside(partOf(text), matches);
    }

    /// @return Whether a word, such as `!!`, stands in the part after a blank or at its start.
    [[nodiscard]] bool hasHistoryWord(std::string_view text)
    {
        auto const isHistory = [](std::string_view rest) {
            return rest.starts_with("!!") || rest.starts_with("!$");
        };
        if (isHistory(text))
            return true;
        return findInPart(text,
                          [&](std::string_view rest) {
                              return Blanks.contains(rest.front()) && isHistory(rest.substr(1));
                          })
               < partOf(text).size();
    }

    [[nodiscard]] bool hasPipeOfErrors(std::string_view text)
    {
        return findInPart(text, [](std::string_view rest) { return rest.starts_with("|&"); })
               < partOf(text).size();
    }

    /// `${x:-y}`, `${#x}`; `${x}` is a variable.
    [[nodiscard]] bool isBraceWithOperator(std::string_view text)
    {
        auto const inside = text.substr(2);
        auto const name = simpleName(inside);
        return name.empty() || !inside.substr(name.size()).starts_with('}');
    }

    /// @return The name in `${…}`, behind a `#` or `!`.
    [[nodiscard]] std::string braceName(std::string_view text)
    {
        auto inside = text.substr(2);
        if (inside.starts_with('#') || inside.starts_with('!'))
            inside.remove_prefix(1);
        auto const name = simpleName(inside);
        return std::string { name.empty() ? std::string_view { "name" } : shownCode(name) };
    }

    /// `$1`, `$@`, `$*` and `$#`.
    [[nodiscard]] bool isArgumentVariable(std::string_view text)
    {
        return text.size() > 1 && (isDigit(text[1]) || std::string_view { "@*#" }.contains(text[1]));
    }

    [[nodiscard]] std::string argumentName(std::string_view text)
    {
        return std::string { text.substr(0, 2) };
    }

    /// @return Whether an operand between `[` and `]` is a variable of a shell.
    [[nodiscard]] bool isShellVariable(std::string_view word) noexcept
    {
        return word.starts_with('$') || word.starts_with("\"$");
    }

    /// `[ -f x ]`, `[ a = b ]` or `[ "$HOME" ]`; `[ x ]` and `[ -x ]` are lists.
    [[nodiscard]] bool isShellTest(std::string_view text)
    {
        constexpr auto Comparisons = std::to_array<std::string_view>(
            { "-eq", "-ne", "-lt", "-le", "-gt", "-ge", "-nt", "-ot", "-ef", "-a", "-o", "=" });
        auto rest = withoutBlanks(text.substr(1));
        auto index = std::size_t { 0 };
        auto first = std::string_view {};
        auto isComparison = false;
        while (!rest.empty() && rest.front() != ']')
        {
            auto const length =
                std::max(findOutside(rest,
                                     [](std::string_view at) {
                                         return Blanks.contains(at.front()) || at.front() == ']';
                                     }),
                         std::size_t { 1 });
            auto const word = rest.substr(0, length);
            if (index == 0)
                first = word;
            else
                isComparison = isComparison || std::ranges::contains(Comparisons, word);
            // An option of `test` with an operand behind it: in a list, an operator would follow.
            if (index == 1 && first.size() > 1 && first.size() <= 3 && first.front() == '-'
                && isLetter(first[1]) && !std::string_view { "+-*/<>=!&|;,." }.contains(word.front()))
                return true;
            ++index;
            rest = withoutBlanks(rest.substr(word.size()));
        }
        return !rest.empty() && (isComparison || (index == 1 && isShellVariable(first)));
    }

    /// `if a; then`, `for x in y; do` or `while a; do`.
    [[nodiscard]] bool hasSemicolonBefore(std::string_view text, std::string_view word)
    {
        return findOutside(text,
                           [&](std::string_view rest) {
                               if (!rest.starts_with(';'))
                                   return false;
                               auto const behind = withoutBlanks(rest.substr(1));
                               return startsWithWord(behind, word);
                           })
               < text.size();
    }

    [[nodiscard]] bool hasThen(std::string_view text)
    {
        return hasSemicolonBefore(text, "then");
    }

    [[nodiscard]] bool hasDo(std::string_view text)
    {
        return hasSemicolonBefore(text, "do");
    }

    /// @return What stands between `in` and the `;` in `for x in …; do`.
    [[nodiscard]] std::string_view wordsOfLoop(std::string_view text)
    {
        auto const behindName = [&] {
            auto const rest = withoutBlanks(text.substr(std::string_view { "for" }.size()));
            return withoutBlanks(rest.substr(simpleName(rest).size()));
        }();
        if (!startsWithWord(behindName, "in"))
            return {};
        auto const words = withoutBlanks(behindName.substr(2));
        return withoutBlanksBehind(
            words.substr(0, findOutside(words, [](std::string_view rest) { return rest.front() == ';'; })));
    }

    /// The loop in Endo for `for x in …; do`, up to the command: over files, the lines of a command, or
    /// words.
    [[nodiscard]] std::string loopOf(std::string_view text)
    {
        auto const name = simpleName(withoutBlanks(text.substr(std::string_view { "for" }.size())));
        auto const words = wordsOfLoop(text);
        auto const isPlain =
            !words.empty() && words.find_first_of("$`'\"\\{}()<>|&~") == std::string_view::npos;
        auto list = std::string {};
        if (words.starts_with("$(") && words.ends_with(')'))
        {
            // Of several commands, the `&` and the pipe would only belong to one.
            auto const command = words.substr(2, words.size() - 3);
            auto const isSingle =
                command.find_first_of(";&\n") == std::string_view::npos && !command.contains("||");
            if (isSingle)
                list = std::format("(& {} | (lines))?", command);
        }
        else if (isPlain && words.find_first_of("*?[") != std::string_view::npos)
        {
            list = std::format("(& ls -d {} | (lines))?", words);
        }
        else if (isPlain)
        {
            for (auto const word: words | std::views::split(' '))
                if (!word.empty())
                    list += std::format("{}\"{}\"", list.empty() ? "" : "; ", std::string_view { word });
            list = std::format("[{}]", list);
        }
        auto loop = std::format("for {} in {} do & cmd ({})", name, list, name);
        if (name.empty() || list.empty() || list.size() > MaxRepeatedCode || !isCode(loop))
            loop = R"(for x in ["a"; "b"] do & cmd (x))";
        return loop;
    }

    /// `case $1 in`
    [[nodiscard]] bool hasIn(std::string_view text)
    {
        return findOutside(text,
                           [](std::string_view rest) {
                               return Blanks.contains(rest.front()) && startsWithWord(rest.substr(1), "in");
                           })
               < text.size();
    }

    /// `function f`
    [[nodiscard]] bool hasFunctionName(std::string_view text)
    {
        return !simpleName(withoutBlanks(text.substr(std::string_view { "function" }.size()))).empty();
    }

    [[nodiscard]] std::string nameBehindFunction(std::string_view text)
    {
        return std::string { shownCode(
            simpleName(withoutBlanks(text.substr(std::string_view { "function" }.size())))) };
    }

    /// `f() {`
    [[nodiscard]] bool isShellFunction(std::string_view text)
    {
        auto const name = simpleName(text);
        if (name.empty())
            return false;
        auto rest = withoutBlanks(text.substr(name.size()));
        return rest.starts_with("()") && withoutBlanks(rest.substr(2)).starts_with('{');
    }

    [[nodiscard]] std::string leadingName(std::string_view text)
    {
        return std::string { shownCode(simpleName(text)) };
    }

    /// `{ echo a; echo b; }`, with a built-in command in front; `{ x = 1; y = 2 }` is a record, and
    /// `{ println "a"; x; }` a block.
    [[nodiscard]] bool isGroup(std::string_view text)
    {
        auto const inside = text.substr(1);
        auto const separator = findOutside(inside, [](std::string_view rest) { return rest.front() == ';'; });
        return startsWithBlank(inside) && separator < inside.size()
               && findBuiltinCommand(wordOf(withoutBlanks(inside))) != nullptr
               && !inside.substr(0, separator).contains('=')
               && findOutside(
                      inside,
                      [](std::string_view rest) {
                          return rest.front() == ';' && withoutBlanks(rest.substr(1)).starts_with('}');
                      })
                      < inside.size();
    }

    /// `(cd dir && make)`: a built-in command, and another command behind it.
    [[nodiscard]] bool isSubshell(std::string_view text)
    {
        auto const inside = withoutBlanks(text.substr(1));
        if (findBuiltinCommand(wordOf(inside)) == nullptr)
            return false;
        auto const end = findOutside(inside, [](std::string_view rest) {
            return rest.front() == ')' || rest.front() == ';' || rest.starts_with("&&")
                   || rest.starts_with("||");
        });
        return end < inside.size() && inside[end] != ')';
    }

    /// `name+=value`
    [[nodiscard]] bool isAppend(std::string_view text)
    {
        auto const name = simpleName(text);
        return !name.empty() && text.substr(name.size()).starts_with("+=");
    }

    [[nodiscard]] std::string appended(std::string_view text)
    {
        auto const name = simpleName(text);
        auto const behind = partOf(text.substr(name.size() + 2));
        auto const value = behind.substr(
            0, findOutside(behind, [](std::string_view rest) { return Blanks.contains(rest.front()); }));
        // `$NAMEfoo` would be another variable.
        auto const isTouched = !value.empty() && isNameByte(value.front());
        auto const variable =
            isTouched ? std::format("{{{}}}", shownCode(name)) : std::string { shownCode(name) };
        auto line = std::format("{}=${}{}", shownCode(name), variable, shownCode(value));
        if (value.empty() || !std::ranges::all_of(value, isDigit))
            return line;
        return std::format(
            "{}, or {} <- {} + {} for a value of Endo", line, shownCode(name), shownCode(name), value);
    }

    /// `name=(a b c)`
    [[nodiscard]] bool isArray(std::string_view text)
    {
        auto const name = simpleName(text);
        return !name.empty() && text.substr(name.size()).starts_with("=(");
    }

    /// `> file` with nothing in front of it.
    [[nodiscard]] bool isRedirectAlone(std::string_view text)
    {
        return !text.starts_with(">=") && !text.starts_with(">(");
    }

    [[nodiscard]] std::string redirectText(std::string_view text)
    {
        return std::string { shownCode(partOf(text)) };
    }

    /// `!ok`
    [[nodiscard]] bool isNegatedName(std::string_view text)
    {
        return !dottedName(text.substr(1)).empty();
    }

    [[nodiscard]] std::string negatedName(std::string_view text)
    {
        return std::string { shownCode(dottedName(text.substr(1))) };
    }

    /// `\ls`
    [[nodiscard]] bool isEscapedName(std::string_view text)
    {
        return text.size() > 1 && isLetter(text[1]);
    }

    [[nodiscard]] std::string escapedName(std::string_view text)
    {
        return std::string { shownCode(simpleName(text.substr(1))) };
    }

    /// `open-json file as Type`; `open-webui serve --x as y` is a program.
    [[nodiscard]] bool hasType(std::string_view text)
    {
        constexpr auto Readers = std::to_array<std::string_view>({ "open-csv", "open-json" });
        return std::ranges::contains(Readers, wordOf(text))
               && findInPart(text, [](std::string_view rest) {
                      return Blanks.contains(rest.front()) && startsWithWord(rest.substr(1), "as");
                  }) < partOf(text).size();
    }

    [[nodiscard]] std::string betweenBackticks(std::string_view text)
    {
        auto const end = text.find('`', 1);
        auto const command = end == std::string_view::npos ? std::string_view {} : text.substr(1, end - 1);
        return std::string { command.empty() ? std::string_view { "command" } : shownCode(command) };
    }

    /// The first entry that fits counts.
    constexpr auto DroppedRows = std::to_array<DroppedRow>({
        { .entry = { .start = "$((",
                     .message = "'$((…))' is not available",
                     .hint = "write the calculation without '$' and the outer parentheses, as in (1 + 2)" } },
        { .entry = { .start = "${",
                     .message = "'${…}' with an operator is not available",
                     .hint = R"(write an expression with env "{}", such as (env "{}" ?| "…"))" },
          .matches = isBraceWithOperator,
          .subject = braceName },
        { .entry = { .start = "$$", .message = "'$$' is not available", .hint = "'jobs' shows the jobs" } },
        { .entry = { .start = "$!", .message = "'$!' is not available", .hint = "'jobs' shows the jobs" } },
        { .entry = { .start = "$'",
                     .message = "'$'…'' is not available",
                     .hint = R"(write "…" with the same text)" } },
        { .entry = { .start = "$",
                     .message = "'{}' is not available",
                     .hint = "give a function parameters, or use 'args' with 'endo -c'" },
          .matches = isArgumentVariable,
          .subject = argumentName },
        { .entry = { .start = "`", .message = "backticks are not available", .hint = "write $({})" },
          .subject = betweenBackticks },
        { .entry = { .start = "[[", .message = "'[[' is not available", .hint = BracketHint } },
        { .entry = { .start = "[ ", .message = "'[' is not a test", .hint = BracketHint },
          .matches = isShellTest },
        { .entry = { .start = "",
                     .message = "a line does not expand the history",
                     .hint = "Ctrl-R searches the history" },
          .matches = hasHistoryWord },
        { .entry = { .start = "! ",
                     .message = "'!' does not negate a command",
                     .hint = "write the command, then '||' and what to run if it fails" } },
        { .entry = { .start = "!", .message = "'!' does not negate a value", .hint = "write not {}" },
          .matches = isNegatedName,
          .subject = negatedName },
        { .entry = { .start = "!",
                     .message = "'!' does not negate a command",
                     .hint = "write the command, then '||' and what to run if it fails" } },
        { .entry = { .start = "if ",
                     .message = "'; then' is not used",
                     .hint = "write if … then & cmd, without ';' and without 'fi'" },
          .matches = hasThen },
        { .entry = { .start = "for ",
                     .message = "'; do' is not used",
                     .hint = "write {}, without ';' and without 'done'" },
          .matches = hasDo,
          .subject = loopOf },
        { .entry = { .start = "while ",
                     .message = "'; do' is not used",
                     .hint = "write while … do & cmd, without ';' and without 'done'" },
          .matches = hasDo },
        { .entry = { .start = "case ",
                     .message = "'case' is not a construct of Endo",
                     .hint = R"(write match x with | "a" -> …)" },
          .matches = hasIn },
        { .entry = { .start = "function ",
                     .message = "'function' is not a construct of Endo",
                     .hint = "write let {} () = & cmd",
                     .where = DroppedIn::Everywhere },
          .matches = hasFunctionName,
          .subject = nameBehindFunction },
        { .entry = { .start = "",
                     .message = "'{}() { … }' does not define a function",
                     .hint = "write let {} () = & cmd",
                     .where = DroppedIn::Everywhere },
          .matches = isShellFunction,
          .subject = leadingName },
        { .entry = { .start = "{",
                     .message = "'{ … }' does not group commands",
                     .hint = "write the commands on lines of their own" },
          .matches = isGroup },
        { .entry = { .start = "(",
                     .message = "'( … )' does not start a shell of its own",
                     .hint = "write cd and the command on lines of their own, and cd back" },
          .matches = isSubshell },
        { .entry = { .start = "", .message = "'+=' is not available", .hint = "write export {}" },
          .matches = isAppend,
          .subject = appended },
        { .entry = { .start = "",
                     .message = "'{}=(…)' does not make an array",
                     .hint = R"(write let {} = ["a"; "b"])" },
          .matches = isArray,
          .subject = leadingName },
        { .entry = { .start = "", .message = "'|&' is not available", .hint = "write cmd 2>&1 | cmd2" },
          .matches = hasPipeOfErrors },
        { .entry = { .start = ">", .message = "a redirect needs a command", .hint = "write true {}" },
          .matches = isRedirectAlone,
          .subject = redirectText },
        { .entry = { .start = "\\",
                     .message = "'\\' in front of a name is not used",
                     .hint = "write & {} for the program" },
          .matches = isEscapedName,
          .subject = escapedName },
        { .entry = { .start = "open-",
                     .message = "reading data with 'as' and a type is not available",
                     .hint = "use Json.query" },
          .matches = hasType },
    });
} // namespace

DroppedSyntax const* findDropped(std::string_view text) noexcept
{
    auto const* const row = findRowIf(DroppedRows, [&](DroppedRow const& candidate) {
        return text.starts_with(candidate.entry.start)
               && (candidate.matches == nullptr || candidate.matches(text));
    });
    return row != nullptr ? &row->entry : nullptr;
}

std::string droppedSubject(DroppedSyntax const& dropped, std::string_view text)
{
    auto const* const row =
        findRowIf(DroppedRows, [&](DroppedRow const& candidate) { return &candidate.entry == &dropped; });
    return row != nullptr && row->subject != nullptr ? row->subject(text) : std::string {};
}

std::string backtickHint(std::string_view source)
{
    return std::format("write $({})", betweenBackticks(source));
}

} // namespace endo::frontend::syntax
