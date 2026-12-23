// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <ranges>
#include <span>
#include <utility>

#include <frontend/Utf8.hpp>
#include <frontend/catalogue/BuiltinCommands.hpp>
#include <frontend/syntax/PromptStart.hpp>
#include <frontend/syntax/PromptText.hpp>
#include <frontend/syntax/ShellText.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <frontend/syntax/Table.hpp>
#include <frontend/syntax/TokenCursor.hpp>

namespace endo::frontend::syntax
{

namespace
{
    // {{{ The start of a part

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

    /// @return The longest start of a text that is a name in scope, and what it means.
    [[nodiscard]] std::pair<std::string_view, WordMeaning> longestName(std::string_view text,
                                                                       WordScope const& scope)
    {
        auto name = dottedName(text);
        while (!name.empty())
        {
            if (auto const meaning = scope.meaningOf(name); meaning.kind != WordKind::Unknown)
                return { name, meaning };
            auto const dot = name.rfind('.');
            name = name.substr(0, dot == std::string_view::npos ? 0 : dot);
        }
        return {};
    }

    [[nodiscard]] Start readStart(std::string_view text, WordScope const& scope)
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
    [[nodiscard]] std::string_view behindName(Start const& start) noexcept
    {
        return start.text.substr(start.name.size());
    }

    /// @return Whether the first word is exactly this one.
    [[nodiscard]] bool hasWord(Start const& start, std::string_view word) noexcept
    {
        return start.word == word;
    }

    /// @return What stands behind the first word, without blanks in front.
    [[nodiscard]] std::string_view behindWord(Start const& start) noexcept
    {
        return withoutBlanks(start.text.substr(start.word.size()));
    }

    [[nodiscard]] constexpr bool isValueKind(WordKind kind) noexcept
    {
        return kind == WordKind::Value || kind == WordKind::List;
    }

    /// Which names can be operands of a calculation that is written without blanks.
    enum class Operands : uint8_t
    {
        AnyName, ///< Every name in scope.
        Numbers, ///< Only values that can be numbers.
    };

    /// @return Whether a text starts with numbers and names in scope that have operators and no blanks
    /// between
    ///         them, as in `3*x`, up to the end of the word. At least one operator is needed.
    [[nodiscard]] bool isCalculation(std::string_view text, WordScope const& scope, Operands operands)
    {
        auto count = std::size_t { 0 };
        while (true)
        {
            if (count > 0 && !text.empty() && std::string_view { "(\"" }.contains(text.front()))
                return operands == Operands::AnyName;
            if (auto const length = numberLength(text); length > 0)
            {
                text.remove_prefix(length);
            }
            else
            {
                auto const [name, meaning] = longestName(text, scope);
                if (name.empty() || (operands == Operands::Numbers && meaning.kind != WordKind::Value))
                    return false;
                text.remove_prefix(name.size());
                if (count > 0 && operands == Operands::AnyName && !text.empty()
                    && std::string_view { ".[?(" }.contains(text.front()) && !text.starts_with(".."))
                    return true;
            }
            if (wordOf(text).empty())
                return count > 0;
            auto const found = operatorOf(text);
            if (found.empty())
                return false;
            text.remove_prefix(found.size());
            ++count;
        }
    }

    // }}}
    // {{{ What the rules look for

    /// The operators that a command would read as a redirect.
    constexpr auto RedirectLike = std::to_array<std::string_view>({ "<", ">", "<<", ">>", "<>" });

    /// The operators that make a value of a variable or an output in front of them. All others can be
    /// arguments of a program that a variable names.
    constexpr auto OperatorsBehindVariable = std::to_array<std::string_view>({ "|>", "==", "!=", "?|" });

    /// The words that start a construct wherever they are the first of a part.
    constexpr auto ConstructWords = std::to_array<std::string_view>({
        "assert",
        "assume",
        "break",
        "continue",
        "for",
        "fun",
        "if",
        "lazy",
        "let",
        "match",
        "private",
        "try",
        "unreachable",
        "while",
        "yield",
    });
    static_assert(std::ranges::is_sorted(ConstructWords));

    [[nodiscard]] bool isNothing(Start const& start)
    {
        return start.text.empty() || start.text.starts_with('#');
    }

    [[nodiscard]] bool isMarkedCommand(Start const& start)
    {
        return start.text.starts_with('&') && !start.text.starts_with("&&");
    }

    [[nodiscard]] bool isConstruct(Start const& start)
    {
        return std::ranges::binary_search(ConstructWords, start.word);
    }

    /// `type X =`, `type X<…>` or `type X 'a`; `type git` is a command of other shells.
    [[nodiscard]] bool isTypeDefinition(Start const& start)
    {
        auto const rest = behindWord(start);
        auto const behind = rest.substr(simpleName(rest).size());
        return hasWord(start, "type") && !simpleName(rest).empty()
               && (behind.starts_with('<') || withoutBlanks(behind).starts_with('=')
                   || withoutBlanks(behind).starts_with('\''));
    }

    /// `seq { … }`; `seq 1 5` is a program.
    [[nodiscard]] bool isSequence(Start const& start)
    {
        return start.simple == "seq"
               && withoutBlanks(start.text.substr(start.simple.size())).starts_with('{');
    }

    /// `module X =`; `module load gcc` is a program.
    [[nodiscard]] bool isModuleDefinition(Start const& start)
    {
        auto const rest = behindWord(start);
        auto const name = dottedName(rest);
        return hasWord(start, "module") && !name.empty()
               && withoutBlanks(rest.substr(name.size())).starts_with('=');
    }

    /// `import Tools.Text`; `import screenshot.png` is a program.
    [[nodiscard]] bool isImport(Start const& start)
    {
        auto const name = wordOf(behindWord(start));
        return hasWord(start, "import") && !name.empty() && dottedName(name) == name
               && std::ranges::all_of(name | std::views::split('.'),
                                      [](auto part) { return isCapitalized(std::string_view { part }); });
    }

    /// `open Text` with a module `Text` in scope; `open Documents` is a program.
    [[nodiscard]] bool isOpen(Start const& start)
    {
        return hasWord(start, "open")
               && start.scope.meaningOf(wordOf(behindWord(start))).kind == WordKind::Module;
    }

    [[nodiscard]] bool isExport(Start const& start)
    {
        return hasWord(start, "export");
    }

    [[nodiscard]] bool isExit(Start const& start)
    {
        return hasWord(start, "exit");
    }

    /// `NAME=`, but not `x==3`.
    [[nodiscard]] bool isVariable(Start const& start)
    {
        auto const behind = start.text.substr(start.simple.size());
        return !start.simple.empty() && behind.starts_with('=') && !behind.starts_with("==");
    }

    [[nodiscard]] bool isTruthWord(Start const& start)
    {
        return hasWord(start, "true") || hasWord(start, "false");
    }

    [[nodiscard]] bool isTruth(Start const& start)
    {
        return isTruthWord(start) && endsPart(behindWord(start));
    }

    /// `true |> not`; `true > a.log` is a command.
    [[nodiscard]] bool isTruthValue(Start const& start)
    {
        return isTruthWord(start)
               && std::ranges::contains(OperatorsBehindVariable, operatorBeforeBlank(behindWord(start)));
    }

    /// A number, a bracket or a calculation.
    [[nodiscard]] bool isPlainValue(Start const& start)
    {
        if (std::string_view { "([{" }.contains(start.text.front()))
            return true;
        if (start.text.front() == '-')
            return start.text.size() > 1 && isDigit(start.text[1]);
        if (!isDigit(start.text.front()))
            return false;
        auto const behind = start.text.substr(numberLength(start.text));
        return behind.size() < start.text.size()
               && (wordOf(behind).empty() || behind.starts_with("..")
                   || isCalculation(start.text, start.scope, Operands::AnyName));
    }

    /// A string that is no program.
    [[nodiscard]] bool isStringValue(Start const& start)
    {
        if (!startsWithString(start.text))
            return false;
        auto const length = stringLength(start.text);
        auto const behind = start.text.substr(length);
        if (behind.starts_with('.') || behind.starts_with('?'))
            return true;
        auto const next = withoutBlanks(behind);
        if (endsPart(next) || next.starts_with("|>"))
            return true;
        auto const found = startsWithBlank(behind) ? operatorBeforeBlank(next) : std::string_view {};
        // `"/opt/my app/run" > a.log` is the habit of every shell.
        auto const isRedirect =
            std::ranges::contains(RedirectLike, found) && start.text.substr(0, length).contains('/');
        return !found.empty() && !isRedirect;
    }

    /// `$HOME |> …`, `$? == 0` or `$(cmd) |> …`; `$EDITOR a.txt` is a command.
    [[nodiscard]] bool isVariableValue(Start const& start)
    {
        if (!start.text.starts_with('$') || startsWithString(start.text))
            return false;
        auto const length = findOutside(
            start.text, [](auto rest) { return WordEnds.contains(rest.front()) && rest.front() != '('; });
        return std::ranges::contains(OperatorsBehindVariable,
                                     operatorBeforeBlank(withoutBlanks(start.text.substr(length))));
    }

    /// `name <- …`, also with fields and indices.
    [[nodiscard]] bool isAssignment(Start const& start)
    {
        if (start.simple.empty())
            return false;
        auto const target = findOutside(start.text, [](std::string_view rest) {
            return rest.front() != '.' && rest.front() != '[' && !isNameByte(rest.front());
        });
        return withoutBlanks(start.text.substr(target)).starts_with("<-");
    }

    [[nodiscard]] bool isPath(Start const& start)
    {
        return start.word.contains('/') || start.word.starts_with('~') || start.word.starts_with('.');
    }

    /// `a/b` with two numbers in scope.
    [[nodiscard]] bool isPathOrDivision(Start const& start)
    {
        return isPath(start) && isCalculation(start.text, start.scope, Operands::Numbers);
    }

    /// @return Whether the first word goes on behind the name, so that it is another word, as in `git-lfs`.
    [[nodiscard]] bool isPartOfWord(Start const& start) noexcept
    {
        auto const behind = behindName(start);
        return !wordOf(behind).empty() && !behind.starts_with('[');
    }

    /// @return Whether the part starts with a function of the user.
    [[nodiscard]] bool isUserFunction(Start const& start)
    {
        constexpr auto Kinds =
            std::to_array({ WordKind::Function, WordKind::UnitFunction, WordKind::VariadicFunction });
        return start.meaning.origin == WordOrigin::User && std::ranges::contains(Kinds, start.meaning.kind)
               && !isPartOfWord(start);
    }

    /// @return Whether the part starts with a value of the user, and not with a longer word.
    [[nodiscard]] bool isUserValue(Start const& start)
    {
        if (start.meaning.origin != WordOrigin::User || !isValueKind(start.meaning.kind))
            return false;
        auto const behind = behindName(start);
        return wordOf(behind).empty() || std::string_view { ".[?," }.contains(behind.front())
               || isCalculation(start.text, start.scope, Operands::AnyName);
    }

    [[nodiscard]] bool isPipe(std::string_view text) noexcept
    {
        return text.starts_with('|') && !text.starts_with("|>") && !text.starts_with("||");
    }

    [[nodiscard]] bool isPipedValue(Start const& start)
    {
        return isUserValue(start) && isPipe(withoutBlanks(behindName(start)));
    }

    [[nodiscard]] bool isPipedFunction(Start const& start)
    {
        return isUserFunction(start) && isPipe(withoutBlanks(behindName(start)));
    }

    /// `x = 3`
    [[nodiscard]] bool isEquation(Start const& start)
    {
        auto const next = withoutBlanks(behindName(start));
        return isUserValue(start) && next.starts_with('=') && !next.starts_with("==");
    }

    [[nodiscard]] bool isUnitCall(Start const& start)
    {
        auto const next = withoutBlanks(behindName(start));
        return isUserFunction(start) && start.meaning.kind == WordKind::UnitFunction
               && (endsPart(next) || next.starts_with("|>") || next.starts_with('&'));
    }

    [[nodiscard]] bool isVariadicCall(Start const& start)
    {
        return isUserFunction(start) && start.meaning.kind == WordKind::VariadicFunction;
    }

    /// A value alone, or with something behind it that only an expression has.
    [[nodiscard]] bool isValueInUse(Start const& start)
    {
        if (!isUserValue(start))
            return false;
        auto const behind = behindName(start);
        auto const next = withoutBlanks(behind);
        if (endsPart(next) || next.starts_with("|>"))
            return true;
        if (startsWithBlank(behind))
            return !operatorBeforeBlank(next).empty();
        return !startsWithBlank(behind.substr(operatorOf(behind).size())) && !behind.starts_with('&')
               && !std::string_view { "(\"'" }.contains(behind.front());
    }

    /// @return Whether the part starts with a module in scope and a dot, though nothing in it has the name.
    [[nodiscard]] bool isMember(Start const& start)
    {
        return start.meaning.kind == WordKind::Module && isCapitalized(start.name)
               && behindName(start).starts_with('.');
    }

    /// The built-in commands with a function of the same name that gives a list.
    struct ListCommand
    {
        std::string_view name; ///< The name.
        std::string_view call; ///< The function, called without a choice of the user.
        bool takesFolder {};   ///< Whether the function has the first argument of the command, too.
    };

    constexpr auto ListCommands = std::to_array<ListCommand>({
        { .name = "ls", .call = "(ls \".\")?", .takesFolder = true },
        { .name = "ps", .call = "ps ()", .takesFolder = false },
    });

    /// `ls |> …`
    [[nodiscard]] bool isStructuredList(Start const& start)
    {
        auto const behind = partOf(start.text).substr(stageOf(start.text).size());
        return findRow(ListCommands, start.word, &ListCommand::name) != nullptr
               && withoutBlanks(behind).starts_with("|>");
    }

    /// `ls`, `ls src` or `ps` alone. With an option they are the programs of the system; with a redirect, a
    /// pipe or several operands `ls` gives one name for each line.
    [[nodiscard]] bool isListAlone(Start const& start)
    {
        auto const* const row = findRow(ListCommands, start.word, &ListCommand::name);
        auto const part = partOf(start.text);
        if (row == nullptr || findOutside(part, [](auto rest) {
                                  return std::string_view { "|<>&" }.contains(rest.front());
                              }) < part.size())
            return false;
        auto const operand = withoutBlanks(part.substr(start.word.size()));
        if (operand.empty())
            return true;
        auto const isSingle =
            findOutside(operand, [](auto rest) { return Blanks.contains(rest.front()); }) == operand.size();
        // Quotes do not change what an option is.
        auto const isOption = operand.substr(startsWithString(operand) ? 1 : 0).starts_with('-');
        return row->takesFolder && isSingle && !isOption && isOneText(operand);
    }

    /// `ls -a |> …` or `ps aux |> …`
    [[nodiscard]] bool isListWithOptions(Start const& start)
    {
        if (!isStructuredList(start))
            return false;
        auto const arguments = withoutBlanks(stageOf(start.text).substr(start.word.size()));
        return arguments.starts_with('-') || arguments.contains(" -")
               || (!arguments.empty() && !findRow(ListCommands, start.word, &ListCommand::name)->takesFolder);
    }

    /// `env "HOME"` or `exec "ls" ["-l"]`; `env "A=1" make` is the program.
    [[nodiscard]] bool isFunctionOfText(Start const& start)
    {
        auto const next = behindWord(start);
        if (!startsWithString(next))
            return false;
        return hasWord(start, "exec")
               || (hasWord(start, "env") && !next.substr(0, stringLength(next)).contains('='));
    }

    [[nodiscard]] bool isKnownCommand(Start const& start)
    {
        return findBuiltinCommand(start.word) != nullptr
               || std::ranges::contains(ProgramsNamedLikeFunctions, start.word);
    }

    /// `sort xs` with a list `xs` in scope, or `head [1; 2]`; `cat [ab].txt` has a pattern.
    [[nodiscard]] bool isCommandWithList(Start const& start)
    {
        if (!isKnownCommand(start) || start.meaning.origin != WordOrigin::Library || start.name != start.word)
            return false;
        auto const next = behindWord(start);
        if (next.starts_with('['))
            return next.substr(0, next.find(']')).find_first_of(" ;\",") != std::string_view::npos
                   || next.starts_with("[]");
        auto const argument = wordOf(next);
        auto const meaning = start.scope.meaningOf(argument);
        return !argument.empty() && meaning.kind == WordKind::List && meaning.origin == WordOrigin::User;
    }

    /// A function or value of the library. Types and modules alone have names of programs, such as `seq`.
    [[nodiscard]] bool isLibraryName(Start const& start)
    {
        constexpr auto Others = std::to_array({ WordKind::Unknown, WordKind::Module, WordKind::Type });
        return start.meaning.origin == WordOrigin::Library
               && !std::ranges::contains(Others, start.meaning.kind) && !isPartOfWord(start);
    }

    [[nodiscard]] bool isAnything(Start const& /*start*/)
    {
        return true;
    }

    // }}}
    // {{{ Hints

    /// @return The calculation of a word with blanks around its operators.
    [[nodiscard]] std::string withSpaces(std::string_view word)
    {
        auto result = std::string {};
        while (!word.empty())
        {
            auto const isOperator = !isNameByte(word.front()) && word.front() != '.';
            auto const found = isOperator ? operatorOf(word) : std::string_view {};
            result += found.empty() ? std::string { word.front() } : std::format(" {} ", found);
            word.remove_prefix(std::max(found.size(), std::size_t { 1 }));
        }
        return result;
    }

    [[nodiscard]] std::string divisionHint(Start const& start)
    {
        return std::format("write {} for the value, or ./{} for the program",
                           shownCode(withSpaces(start.word)),
                           shownCode(start.word));
    }

    [[nodiscard]] std::string pipedValueHint(Start const& start)
    {
        auto const behind = withoutBlanks(partOf(withoutBlanks(behindName(start))).substr(1));
        auto const receiver = stageOf(behind);
        return std::format("write {} <<< ({}){} to pass its text, or & {} to run the program",
                           receiver.empty() ? "…" : shownCode(receiver),
                           start.name,
                           shownCode(behind.substr(receiver.size())),
                           shownCode(partOf(start.text)));
    }

    [[nodiscard]] std::string pipedFunctionHint(Start const& start)
    {
        return std::format("write '|>' to pass its result to a function, or & {} to run the program",
                           shownCode(partOf(start.text)));
    }

    [[nodiscard]] std::string equationHint(Start const& start)
    {
        auto const value = shownCode(withoutBlanks(partOf(withoutBlanks(behindName(start))).substr(1)));
        return std::format("write let {0} = {1} for a new value, or {0} <- {1} to change it",
                           start.name,
                           value.empty() ? std::string_view { "…" } : value);
    }

    [[nodiscard]] std::string programHint(Start const& start)
    {
        return std::format("write & {} to run the program", shownCode(partOf(start.text)));
    }

    [[nodiscard]] std::string listHint(Start const& start)
    {
        return std::format("write {} |> … for the list, or (& {})? |> … for the text of the command",
                           findRow(ListCommands, start.word, &ListCommand::name)->call,
                           shownCode(stageOf(start.text)));
    }

    [[nodiscard]] std::string functionHint(Start const& start)
    {
        return std::format("write ({}) to call the function, or & {} to run the command",
                           shownCode(stageOf(start.text)),
                           shownCode(stageOf(start.text)));
    }

    // }}}

    /// A rule: what a part looks like, and what it is then.
    struct StartRule
    {
        bool (*matches)(Start const& start) = nullptr;     ///< Whether a part looks like this.
        StartKind kind {};                                 ///< What it is.
        std::string_view message;                          ///< For Ambiguous; `{}` stands for the first word.
        std::string (*hint)(Start const& start) = nullptr; ///< For Ambiguous: what to write.
    };

    /// @return A rule for a part that is no mistake.
    [[nodiscard]] constexpr StartRule rule(bool (*matches)(Start const& start), StartKind kind) noexcept
    {
        return { .matches = matches, .kind = kind, .message = {}, .hint = nullptr };
    }

    /// The rules of D2; the first one that matches counts.
    constexpr auto StartRules = std::to_array<StartRule>({
        rule(isNothing, StartKind::Nothing),
        rule(isMarkedCommand, StartKind::Command),
        rule(isConstruct, StartKind::Construct),
        rule(isTypeDefinition, StartKind::Construct),
        rule(isSequence, StartKind::Construct),
        rule(isModuleDefinition, StartKind::Construct),
        rule(isImport, StartKind::Construct),
        rule(isOpen, StartKind::Construct),
        rule(isExport, StartKind::Export),
        rule(isExit, StartKind::Exit),
        rule(isVariable, StartKind::Variables),
        rule(isTruth, StartKind::Truth),
        rule(isTruthValue, StartKind::Value),
        rule(isPlainValue, StartKind::Value),
        rule(isStringValue, StartKind::Value),
        rule(isVariableValue, StartKind::Value),
        { .matches = isPathOrDivision,
          .kind = StartKind::Ambiguous,
          .message = "'{}' can be a value or the path of a program",
          .hint = divisionHint },
        rule(isPath, StartKind::Command),
        rule(isAssignment, StartKind::Assignment),
        { .matches = isPipedValue,
          .kind = StartKind::Ambiguous,
          .message = "'{}' is a value, and only a command can stand in front of '|'",
          .hint = pipedValueHint },
        { .matches = isPipedFunction,
          .kind = StartKind::Ambiguous,
          .message = "'{}' is a function, and only a command can stand in front of '|'",
          .hint = pipedFunctionHint },
        { .matches = isEquation,
          .kind = StartKind::Ambiguous,
          .message = "'=' does not compare, and it does not change '{}'",
          .hint = equationHint },
        rule(isUnitCall, StartKind::UnitCall),
        rule(isVariadicCall, StartKind::VariadicCall),
        rule(isUserFunction, StartKind::Value),
        rule(isValueInUse, StartKind::Value),
        { .matches = isUserValue,
          .kind = StartKind::Ambiguous,
          .message = "'{}' is a value, so this is not a command",
          .hint = programHint },
        rule(isMember, StartKind::Value),
        { .matches = isListWithOptions,
          .kind = StartKind::Ambiguous,
          .message = "'{}' takes no options in front of '|>'",
          .hint = listHint },
        rule(isStructuredList, StartKind::StructuredList),
        rule(isListAlone, StartKind::StructuredList),
        rule(isFunctionOfText, StartKind::Value),
        { .matches = isCommandWithList,
          .kind = StartKind::Ambiguous,
          .message = "'{}' is a command here, and a command does not take a list",
          .hint = functionHint },
        rule(isKnownCommand, StartKind::Command),
        rule(isLibraryName, StartKind::Value),
        rule(isAnything, StartKind::Command),
    });
} // namespace

PromptStart classifyStart(std::string_view text, WordScope const& scope)
{
    auto const start = readStart(withoutBlanks(text), scope);
    // The last rule matches everything.
    auto const& found = *findRowIf(StartRules, [&](StartRule const& row) { return row.matches(start); });
    if (found.hint == nullptr)
        return { .kind = found.kind, .message = {}, .hint = {} };
    auto const subject = start.name.empty() ? start.word : start.name;
    return { .kind = found.kind, .message = filled(found.message, subject), .hint = found.hint(start) };
}

} // namespace endo::frontend::syntax
