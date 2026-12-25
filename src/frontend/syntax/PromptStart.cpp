// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <utility>

#include <frontend/Utf8.hpp>
#include <frontend/catalogue/BuiltinCommands.hpp>
#include <frontend/catalogue/ForeignCommands.hpp>
#include <frontend/syntax/DroppedSyntax.hpp>
#include <frontend/syntax/PromptBlock.hpp>
#include <frontend/syntax/PromptOperand.hpp>
#include <frontend/syntax/PromptStart.hpp>
#include <frontend/syntax/PromptStartHints.hpp>
#include <frontend/syntax/PromptText.hpp>
#include <frontend/syntax/ShellText.hpp>
#include <frontend/syntax/Table.hpp>
#include <frontend/syntax/TokenCursor.hpp>

namespace endo::frontend::syntax
{

namespace
{
    // {{{ What the rules look for

    [[nodiscard]] constexpr bool isValueKind(WordKind kind) noexcept
    {
        return kind == WordKind::Value || kind == WordKind::List;
    }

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

    /// `type X =`, `type X<…>` or `type X 'a`; `type git` is a command of other shells. The same behind a
    /// `gc`, which is a program if it stands in front of anything else.
    [[nodiscard]] bool isTypeDefinition(Start const& start)
    {
        auto const isMarked = hasWord(start, "gc") && startsCollectedType(start.text);
        auto const rest = isMarked
                              ? withoutBlanks(behindWord(start).substr(std::string_view { "type" }.size()))
                              : behindWord(start);
        auto const behind = rest.substr(simpleName(rest).size());
        return (isMarked || hasWord(start, "type")) && !simpleName(rest).empty()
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

    /// `import Tools.Text`
    [[nodiscard]] bool isImport(Start const& start)
    {
        auto const name = wordOf(behindWord(start));
        return hasWord(start, "import") && !name.empty() && dottedName(name) == name
               && std::ranges::all_of(name | std::views::split('.'),
                                      [](auto part) { return isCapitalized(std::string_view { part }); });
    }

    /// `import lower`, `import "Text.endo"`. Never the program of this name: that of ImageMagick writes the
    /// file that it is given, so a slip would overwrite a module.
    [[nodiscard]] bool isWrongImport(Start const& start)
    {
        return hasWord(start, "import") && !isImport(start);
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

    /// @return Whether a calculation goes on as a value, given what follows it.
    [[nodiscard]] bool isValueBehind(std::string_view rest, WordScope const& scope)
    {
        return (!rest.empty() && std::string_view { "([\"'$" }.contains(rest.front()))
               || goesOnAsValue(rest, scope);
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
        if (behind.size() < start.text.size() && (wordOf(behind).empty() || behind.starts_with("..")))
            return true;
        // `2024/filter.sh` is a path, and `2/x` can be one.
        auto const operands = start.word.contains('/') ? Operands::Numbers : Operands::AllValues;
        auto const rest = behindCalculation(start.text, start.scope, operands);
        return rest.has_value() && isValueBehind(*rest, start.scope);
    }

    /// @return Whether a string is certainly closed and could name a program: it has a `/` or is one
    /// variable.
    [[nodiscard]] bool canBeProgram(std::string_view string)
    {
        auto const quote = string.find_first_of("\"'");
        if (string.size() < quote + 3 || string.back() != string[quote])
            return false;
        auto const text = string.substr(quote + 1, string.size() - quote - 2);
        if (text.contains('/'))
            return true;
        if (string.front() != '"' || !text.starts_with('$'))
            return false;
        auto const name = text.substr(1);
        return simpleName(name) == name || (name.starts_with('{') && name.find('}') == name.size() - 1);
    }

    /// `"/opt/my app/run"` or `"$SHELL"` alone, and `"my prog" > out.txt`: a text or a program.
    [[nodiscard]] bool isTextOrProgram(Start const& start)
    {
        auto const string = leadingString(start.text);
        if (string.empty())
            return false;
        auto const behind = start.text.substr(string.size());
        auto const next = withoutBlanks(behind);
        if (endsPart(next))
            return canBeProgram(string);
        // `"/opt/my app/run" > a.log` is the habit of every shell, so that is a command.
        auto const isRedirect = next.starts_with('>') || next.starts_with('<');
        return startsWithBlank(behind) && !operatorBeforeBlank(next).empty()
               && readsAsArgument(next, start.scope) && !(isRedirect && canBeProgram(string));
    }

    /// A string that is no program.
    [[nodiscard]] bool isStringValue(Start const& start)
    {
        auto const string = leadingString(start.text);
        if (string.empty())
            return false;
        auto const behind = start.text.substr(string.size());
        if (behind.starts_with('.') || behind.starts_with('?'))
            return true;
        auto const next = withoutBlanks(behind);
        if (endsPart(next) || next.starts_with("|>"))
            return true;
        auto const isRedirect = (next.starts_with('>') || next.starts_with('<')) && !next.starts_with("<>");
        return startsWithBlank(behind) && !operatorBeforeBlank(next).empty()
               && !(isRedirect && canBeProgram(string));
    }

    /// `$HOME |> …`, `$? == 0`, `$(cmd)` or `$(cmd) |> …`; `$EDITOR a.txt` is a command.
    [[nodiscard]] bool isVariableValue(Start const& start)
    {
        if (!start.text.starts_with('$') || startsWithString(start.text))
            return false;
        // `$?` is a number, and no program has one as its name. An output alone is shown, not run.
        constexpr auto ExitCode = std::string_view { "$?" };
        if (start.text.starts_with(ExitCode))
            return startsWithBlank(start.text.substr(ExitCode.size()))
                   || endsPart(start.text.substr(ExitCode.size()));
        if (auto const output = substitutionLength(start.text))
        {
            auto const behind = start.text.substr(*output);
            if (!behind.starts_with('#') && endsPart(withoutBlanks(behind)))
                return true;
        }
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

    /// `a/b` with values of the user, or with one and a number.
    [[nodiscard]] bool isPathOrDivision(Start const& start)
    {
        return isPath(start) && behindCalculation(start.text, start.scope, Operands::UserValues).has_value();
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
               || behindCalculation(start.text, start.scope, Operands::AllValues).has_value();
    }

    /// `gcc-13 a.c` with a value `gcc`, or `1+2 a`: a calculation, but what follows are arguments.
    [[nodiscard]] bool isCalculationWithArguments(Start const& start)
    {
        if (!isUserValue(start) && !isDigit(start.text.front()))
            return false;
        auto const rest = behindCalculation(start.text, start.scope, Operands::AllValues);
        return rest.has_value() && !isValueBehind(*rest, start.scope);
    }

    [[nodiscard]] bool isPipe(std::string_view text) noexcept
    {
        return text.starts_with('|') && !text.starts_with("|>") && !text.starts_with("||");
    }

    [[nodiscard]] bool isPipedValue(Start const& start)
    {
        return isUserValue(start) && isPipe(withoutBlanks(behindName(start)));
    }

    [[nodiscard]] bool isVariadicCall(Start const& start)
    {
        return isUserFunction(start) && start.meaning.kind == WordKind::VariadicFunction;
    }

    /// One with `...rest` can have words in front of the `|`, so the parser reports it.
    [[nodiscard]] bool isPipedFunction(Start const& start)
    {
        return isUserFunction(start) && !isVariadicCall(start) && isPipe(withoutBlanks(behindName(start)));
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
               && (endsPart(next) || startsLineComment(next) || next.starts_with("|>")
                   || next.starts_with('&'));
    }

    /// @param text What follows a value and blanks.
    /// @return Whether it starts with a word of a program: a path, or a name that nothing has.
    [[nodiscard]] bool startsWithArgument(std::string_view text, WordScope const& scope)
    {
        if (text.starts_with('.') || text.starts_with('~'))
            return true;
        auto const name = simpleName(text);
        auto const* const word = findWord(name);
        auto const isKeyword = word != nullptr && word->role != WordRole::Contextual;
        return !name.empty() && name != "_" && !isKeyword && longestName(text, scope).first.empty();
    }

    /// A value alone, or with something behind it that only an expression has.
    [[nodiscard]] bool isValueInUse(Start const& start)
    {
        if (!isUserValue(start))
            return false;
        if (auto const rest = behindCalculation(start.text, start.scope, Operands::AllValues))
            return isValueBehind(*rest, start.scope);
        auto const behind = behindName(start);
        auto const rest = behindAccess(behind);
        // A field or an element can be a function with an argument behind it.
        auto const next = withoutBlanks(rest);
        auto const isCall = rest.size() < behind.size() && startsWithBlank(rest) && !next.starts_with('-')
                            && operatorOf(next).empty() && !next.starts_with('&') && !next.starts_with('|')
                            && !startsWithArgument(next, start.scope);
        return isCall || goesOnAsValue(rest, start.scope);
    }

    /// @return Whether the part starts with a module or type in scope and a dot, though nothing in it has the
    ///         name.
    [[nodiscard]] bool isMember(Start const& start)
    {
        return (start.meaning.kind == WordKind::Module || start.meaning.kind == WordKind::Type)
               && isCapitalized(start.name) && behindName(start).starts_with('.');
    }

    /// @return The list command that a part starts with, or null. `ls"a"` is another word.
    [[nodiscard]] ListCommand const* listCommandOf(Start const& start) noexcept
    {
        auto const behind = start.text.substr(start.word.size());
        auto const isTouched = !behind.empty() && std::string_view { "\"'(" }.contains(behind.front());
        return isTouched ? nullptr : findRow(ListCommands, start.word, &ListCommand::name);
    }

    /// `ls |> …`
    [[nodiscard]] bool isStructuredList(Start const& start)
    {
        auto const stage = stageOf(start.text);
        auto const behind = partOf(start.text).substr(stage.size());
        // In `ls & a |> f`, the `|>` belongs to another command.
        auto const isInBackground =
            findOutside(stage, [](std::string_view rest) { return rest.starts_with('&'); }) < stage.size();
        return listCommandOf(start) != nullptr && !isInBackground && withoutBlanks(behind).starts_with("|>");
    }

    /// `ls`, `ls src` or `ps` alone. With an option they are the programs of the system; with a redirect, a
    /// pipe or several operands `ls` gives one name for each line.
    [[nodiscard]] bool isListAlone(Start const& start)
    {
        auto const* const row = listCommandOf(start);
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

    /// `env "HOME"`; `env "A=1" make` is the program.
    [[nodiscard]] bool isEnvOfText(Start const& start)
    {
        auto const string = leadingString(behindWord(start));
        return hasWord(start, "env") && !string.empty() && !string.contains('=');
    }

    /// `env "/bin/zsh"`: the program would run a shell, the function would look for a variable of that name.
    [[nodiscard]] bool isEnvOfProgram(Start const& start)
    {
        return isEnvOfText(start) && canBeProgram(leadingString(behindWord(start)));
    }

    [[nodiscard]] bool isExecOfText(Start const& start)
    {
        return hasWord(start, "exec") && startsWithString(behindWord(start));
    }

    /// `exec "ls" ["-l"]`; without a list, `exec "$SHELL"` is that of other shells.
    [[nodiscard]] bool isExecWithList(Start const& start)
    {
        auto const next = behindWord(start);
        auto const list = withoutBlanks(next.substr(leadingString(next).size()));
        return isExecOfText(start)
               && (list.starts_with('[') || list.starts_with('(')
                   || longestName(list, start.scope).second.kind == WordKind::List);
    }

    [[nodiscard]] bool isKnownCommand(Start const& start)
    {
        return findBuiltinCommand(start.word) != nullptr
               || std::ranges::contains(ProgramsNamedLikeFunctions, start.word);
    }

    /// A command of another shell, which the parser of commands reports. `exec` is also a function: with a
    /// list, or with a value of the user, it stays what it is.
    [[nodiscard]] bool isForeignCommand(Start const& start)
    {
        if (findForeignCommand(start.word) == nullptr || start.meaning.origin == WordOrigin::User)
            return false;
        if (start.word != "exec")
            return true;
        auto const operand = wordOf(behindWord(start));
        return !operand.empty() && !partOf(start.text).contains('[')
               && start.scope.meaningOf(operand).origin != WordOrigin::User;
    }

    /// @param text An argument of a command and what follows it.
    /// @return Whether it is a list such as `[1; 2]`; `[ab].txt` is a pattern.
    [[nodiscard]] bool startsWithList(std::string_view text)
    {
        return text.starts_with("[]")
               || (text.starts_with('[')
                   && text.substr(0, text.find(']')).find_first_of(" ;\",") != std::string_view::npos);
    }

    /// @param name A name.
    /// @return Whether it is a list of the user.
    [[nodiscard]] bool isUserList(std::string_view name, WordScope const& scope)
    {
        auto const meaning = scope.meaningOf(name);
        return !name.empty() && meaning.kind == WordKind::List && meaning.origin == WordOrigin::User;
    }

    /// @param inner What stands in parentheses.
    /// @return Whether it is a function, such as `fun x -> x + 1`, `_ > 1` or its name, or a list of the
    /// user.
    [[nodiscard]] bool isFunctionOrList(std::string_view inner, WordScope const& scope)
    {
        constexpr auto Functions =
            std::to_array({ WordKind::Function, WordKind::UnitFunction, WordKind::VariadicFunction });
        inner = withoutBlanksBehind(withoutBlanks(inner));
        if (inner.empty())
            return false;
        auto isInName = false;
        auto const placeholder = findOutside(inner, [&](std::string_view rest) {
            auto const isFound = !isInName && simpleName(rest) == "_";
            isInName = isNameByte(rest.front());
            return isFound;
        });
        return wordOf(inner) == "fun" || placeholder < inner.size() || startsWithList(inner)
               || isUserList(inner, scope) || std::ranges::contains(Functions, scope.meaningOf(inner).kind);
    }

    /// @param arguments The words behind a command.
    /// @return Whether one of them is a list or a function, which no program can take.
    [[nodiscard]] bool hasListOrFunction(std::string_view arguments, WordScope const& scope)
    {
        while (!arguments.empty())
        {
            // The name behind a `>` is that of a file.
            auto const isFile = arguments.starts_with('>') || arguments.starts_with('<');
            if (isFile)
                arguments = withoutBlanks(
                    arguments.substr(std::min(arguments.find_first_not_of("<>&"), arguments.size())));
            auto const length = std::max(findOutside(arguments,
                                                     [](std::string_view rest) {
                                                         return Blanks.contains(rest.front())
                                                                || rest.front() == '>' || rest.front() == '<';
                                                     }),
                                         std::size_t { 1 });
            auto const word = arguments.substr(0, length);
            auto const isParen = word.starts_with('(') && word.ends_with(')');
            if (!isFile
                && (startsWithList(word) || isUserList(word, scope)
                    || (isParen && isFunctionOrList(word.substr(1, word.size() - 2), scope))))
                return true;
            arguments = withoutBlanks(arguments.substr(word.size()));
        }
        return false;
    }

    /// `sort xs` with a list `xs` in scope, `head 3 [1; 2]`, or `find (_ > 1) xs`.
    [[nodiscard]] bool isCommandWithList(Start const& start)
    {
        if (!isKnownCommand(start) || start.meaning.origin != WordOrigin::Library || start.name != start.word)
            return false;
        return hasListOrFunction(withoutBlanks(stageOf(start.text).substr(start.word.size())), start.scope);
    }

    /// A function or value of the library. Types and modules alone have names of programs, such as `seq`.
    [[nodiscard]] bool isLibraryName(Start const& start)
    {
        constexpr auto Others = std::to_array({ WordKind::Unknown, WordKind::Module, WordKind::Type });
        return start.meaning.origin == WordOrigin::Library
               && !std::ranges::contains(Others, start.meaning.kind) && !isPartOfWord(start);
    }

    /// `println "a" > log.txt`, where `>` would compare. A name without a dot can be a mistake in the name of
    /// a value.
    [[nodiscard]] bool isCallIntoFile(Start const& start)
    {
        auto const isCall = isUserFunction(start) ? start.meaning.kind != WordKind::VariadicFunction
                                                  : isLibraryName(start) && !isKnownCommand(start);
        return isCall && !fileTargetOf(start).file.empty();
    }

    [[nodiscard]] bool isAnything(Start const& /*start*/)
    {
        return true;
    }

    // }}}

    /// `else`, `done` and the like, unless the user has defined a value of that name.
    [[nodiscard]] bool isBlockWord(Start const& start)
    {
        auto const* const word = findBlockWord(start.text);
        return word != nullptr && !word->message.empty() && start.meaning.origin != WordOrigin::User;
    }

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
        { .matches = isWrongImport,
          .kind = StartKind::Ambiguous,
          .message = "'import' needs the name of a module",
          .hint = importHint },
        rule(isOpen, StartKind::Construct),
        rule(isExport, StartKind::Export),
        rule(isExit, StartKind::Exit),
        rule(isVariable, StartKind::Variables),
        rule(isTruth, StartKind::Truth),
        rule(isTruthValue, StartKind::Value),
        rule(isPlainValue, StartKind::Value),
        { .matches = isTextOrProgram,
          .kind = StartKind::Ambiguous,
          .message = "this can be a text or a program",
          .hint = textHint },
        rule(isStringValue, StartKind::Value),
        rule(isVariableValue, StartKind::Value),
        { .matches = isPathOrDivision,
          .kind = StartKind::Ambiguous,
          .message = "'{}' can be a value or the path of a program",
          .hint = divisionHint },
        rule(isPath, StartKind::Command),
        { .matches = isCalculationWithArguments,
          .kind = StartKind::Ambiguous,
          .message = "'{}' is a value, but what follows looks like the arguments of a program",
          .hint = calculationHint },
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
        { .matches = isCallIntoFile,
          .kind = StartKind::Ambiguous,
          .message = "'>' compares behind a function, and does not write to a file",
          .hint = fileHint },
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
        { .matches = isEnvOfProgram,
          .kind = StartKind::Ambiguous,
          .message = "'env' in front of a text looks for a variable, but this can be a program",
          .hint = envHint },
        rule(isEnvOfText, StartKind::Value),
        rule(isExecWithList, StartKind::Value),
        rule(isForeignCommand, StartKind::Command),
        { .matches = isExecOfText,
          .kind = StartKind::Ambiguous,
          .message = "'exec' does not replace the shell",
          .hint = execHint },
        { .matches = isCommandWithList,
          .kind = StartKind::Ambiguous,
          .message = "'{}' is a command here, and a command does not take a list or a function",
          .hint = functionHint },
        rule(isKnownCommand, StartKind::Command),
        rule(isLibraryName, StartKind::Value),
        rule(isAnything, StartKind::Command),
    });

    /// @return The first rule of D2 that fits.
    [[nodiscard]] StartRule const& ruleOf(Start const& start)
    {
        // The last rule matches everything.
        return *findRowIf(StartRules, [&](StartRule const& row) { return row.matches(start); });
    }

    /// The names in scope, and those whose definition failed as if they were values or modules.
    class ScopeWithUndefined final: public WordScope
    {
      public:
        /// @param scope The names in scope; must outlive this object.
        /// @param kind What the others are.
        ScopeWithUndefined(WordScope const& scope, WordKind kind) noexcept: _scope { &scope }, _kind { kind }
        {
        }

        [[nodiscard]] WordMeaning meaningOf(std::string_view name) const override
        {
            if (_scope->whyUndefined(name).empty())
                return _scope->meaningOf(name);
            if (_asked.empty())
                _asked = name;
            return { .kind = _kind, .origin = WordOrigin::User };
        }

        /// @return The first such name that a rule has asked for; empty if there was none.
        [[nodiscard]] std::string const& asked() const noexcept { return _asked; }

      private:
        WordScope const* _scope;
        WordKind _kind;
        mutable std::string _asked; ///< Only notes a question, as the interface is constant.
    };

    /// Finds a part that would not be a command if the definition of a name in it had not failed: `ok`, or
    /// `n-1`, but not `ok-tool`. A program of that name must not run instead.
    /// @param start The part.
    /// @param kind What it is.
    /// @return The error; nothing if it is a command all the same.
    [[nodiscard]] std::optional<PromptStart> undefinedStart(Start const& start, StartKind kind)
    {
        if ((kind != StartKind::Command && kind != StartKind::StructuredList) || isMarkedCommand(start))
            return std::nullopt;
        for (auto const meaning: { WordKind::Value, WordKind::Module })
        {
            auto const scope = ScopeWithUndefined { start.scope, meaning };
            auto const asIfDefined = ruleOf(readStart(start.text, scope)).kind;
            if (scope.asked().empty() || asIfDefined == kind || asIfDefined == StartKind::Command)
                continue;
            return PromptStart { .kind = StartKind::Ambiguous,
                                 .message = undefinedMessage(shownCode(scope.asked()),
                                                             start.scope.whyUndefined(scope.asked())),
                                 .hint = std::format("write it again, or & {} for a program of that name",
                                                     shownCode(start.word)) };
        }
        return std::nullopt;
    }
} // namespace

PromptStart classifyStart(std::string_view text, WordScope const& scope)
{
    auto const start = readStart(withoutBlanks(text), scope);
    if (auto const* const dropped = findDropped(start.text))
    {
        auto const what = droppedSubject(*dropped, start.text);
        return { .kind = StartKind::Ambiguous,
                 .message = filled(dropped->message, what),
                 .hint = filled(dropped->hint, what) };
    }
    if (isBlockWord(start))
    {
        auto const& word = *findBlockWord(start.text);
        return { .kind = StartKind::Ambiguous,
                 .message = std::string { word.message },
                 .hint = std::string { word.hint } };
    }
    auto const& found = ruleOf(start);
    if (auto undefined = undefinedStart(start, found.kind))
        return *std::move(undefined);
    if (found.hint == nullptr)
        return { .kind = found.kind, .message = {}, .hint = {} };
    auto const subject = start.name.empty() ? start.word : start.name;
    return { .kind = found.kind, .message = filled(found.message, subject), .hint = found.hint(start) };
}

} // namespace endo::frontend::syntax
