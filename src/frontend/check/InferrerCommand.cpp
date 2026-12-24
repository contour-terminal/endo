// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <frontend/check/CommandPlaces.hpp>
#include <frontend/check/Inferrer.hpp>
#include <frontend/check/PromptOnlyCommands.hpp>
#include <frontend/check/Rules.hpp>
#include <frontend/syntax/ShellText.hpp>
#include <frontend/syntax/Table.hpp>

/// Commands and pipelines.
namespace endo::frontend
{

namespace
{
    using typedtree::Primitive;

    /// What a message says about a command that only the prompt has.
    struct PromptOnlyInfo
    {
        std::string_view name;   ///< The command.
        std::string_view reason; ///< Added to the message; empty if there is nothing to say.
        std::string_view hint;   ///< What to write instead; empty if there is nothing.
    };

    constexpr auto NoJobs = std::string_view { ", since files have no jobs" };
    constexpr auto WhereSourceRuns = std::string_view { ", in init.endo and in a file that 'source' runs" };

    /// Those for which there is more to say than that.
    constexpr auto PromptOnlyInfos = std::to_array<PromptOnlyInfo>({
        { .name = ".", .reason = WhereSourceRuns, .hint = "write 'import' to use another file" },
        { .name = "bg", .reason = NoJobs, .hint = "" },
        { .name = "bind", .reason = "", .hint = R"(write (Shell.bind "ctrl+t" "transpose")? in init.endo)" },
        { .name = "exit", .reason = "", .hint = "write 'exit' without '&'" },
        { .name = "export", .reason = "", .hint = "write 'let export NAME = value'" },
        { .name = "fg", .reason = NoJobs, .hint = "" },
        { .name = "jobs", .reason = NoJobs, .hint = "" },
        { .name = "set", .reason = "", .hint = "write 'let export NAME = value'" },
        { .name = "source", .reason = WhereSourceRuns, .hint = "write 'import' to use another file" },
        { .name = "source-env",
          .reason = "",
          .hint = R"(write (Shell.loadEnvironment "script.sh" [])? in init.endo)" },
        { .name = "unset", .reason = "", .hint = "leave the variable out of a command: & env -u NAME cmd" },
        { .name = "wait", .reason = NoJobs, .hint = "" },
    });

    /// A command that the front end rewrites at the start of a line, so it means nothing elsewhere.
    struct RewrittenCommand
    {
        std::string_view name; ///< The command.
        std::string_view hint; ///< What to write.
    };

    constexpr auto RewrittenCommands = std::to_array<RewrittenCommand>({
        { .name = "exit", .hint = "write exit without '&', on its own" },
        { .name = "export", .hint = "write export NAME=value without '&', on its own" },
        { .name = "set", .hint = "write export NAME=value" },
    });

    /// The commands that run a file of Endo. For those of other shells there is another one.
    constexpr auto SourceCommands = std::to_array<std::string_view>({ ".", "source" });

    /// The built-in command that ends a script or the shell.
    constexpr auto ExitCommand = std::string_view { "exit" };
    /// The built-in command that changes the working directory.
    constexpr auto ChangeDirectory = std::string_view { "cd" };
    /// The built-in command that takes one line of its input.
    constexpr auto ReadLine = std::string_view { "read" };
    /// The options of `read` that have a value behind them.
    constexpr auto ReadOptionsWithValue = std::to_array<std::string_view>({ "-p", "-n", "-t", "-d" });
    /// The built-in commands that run an external program.
    constexpr auto ProgramRunners = std::to_array<std::string_view>({ "timeout" });

    constexpr auto MatchInstead = std::string_view { "put the command in parentheses and use 'match'" };

    /// @return The text of a word without anything special in it, also in quotes; nothing for other
    /// arguments.
    [[nodiscard]] std::optional<std::string_view> plainWord(syntax::CommandArgument const& argument)
    {
        if (argument.parts.size() != 1)
            return std::nullopt;
        auto const& part = argument.parts.front();
        if (part.kind == syntax::WordPartKind::Text)
            return part.text;
        // Only a quoted part has a literal, without its quotes.
        auto const* const quoted = part.value ? std::get_if<syntax::StringLit>(&part.value->node) : nullptr;
        return quoted == nullptr ? std::nullopt : std::optional<std::string_view> { quoted->value };
    }

    /// @return How an argument ends, if that is written out; nothing if it shows only when it runs.
    [[nodiscard]] std::optional<std::string_view> endOf(syntax::CommandArgument const& argument)
    {
        if (argument.kind != syntax::ArgumentKind::Word || argument.parts.empty())
            return std::nullopt;
        auto const& part = argument.parts.back();
        if (!part.value)
            return part.text;
        auto const* const quoted = std::get_if<syntax::StringLit>(&part.value->node);
        return quoted == nullptr ? std::nullopt : std::optional<std::string_view> { quoted->value };
    }

    /// @return The first argument of `read` that is the name of a variable, or null if there is none.
    [[nodiscard]] syntax::CommandArgument const* variableOfRead(
        std::span<syntax::CommandArgument const> arguments)
    {
        auto isValue = false;
        for (auto const& argument: arguments)
        {
            auto const word = plainWord(argument);
            auto const isOption = word && word->starts_with('-');
            if (word && !isOption && !isValue)
                return &argument;
            isValue = isOption && !isValue && std::ranges::contains(ReadOptionsWithValue, *word);
        }
        return nullptr;
    }
} // namespace

std::optional<PromptOnlyText> promptOnlyText(std::string_view name, std::span<std::string const> words)
{
    auto const* const builtin = findBuiltinCommand(name);
    if (builtin == nullptr || builtin->use != CommandUse::PromptOnly)
        return std::nullopt;
    auto const* const info = syntax::findRow(PromptOnlyInfos, name, &PromptOnlyInfo::name);
    auto text = PromptOnlyText {
        .message =
            std::format("'{}' is only available at the prompt{}", name, info == nullptr ? "" : info->reason),
        .hint = std::string { info == nullptr ? "" : info->hint },
    };
    // The keys of the user, unless they show or remove bindings, for which files have nothing.
    if (name == "bind" && (words.empty() || words.front().starts_with('-')))
        text.hint = "files can only make a binding, with Shell.bind in init.endo";
    else if (name == "bind" && words.size() == 2)
        text.hint = std::format("write (Shell.bind \"{}\" \"{}\")? in init.endo",
                                syntax::shownCode(words[0]),
                                syntax::shownCode(words[1]));
    return text;
}

// {{{ Words

void Inferrer::checkWord(syntax::CommandArgument const& word)
{
    for (auto const& part: word.parts)
        if (part.value)
            check(*part.value, primitive(Primitive::Str));
}

void Inferrer::checkCommandArgument(syntax::CommandArgument const& argument)
{
    switch (argument.kind)
    {
        case syntax::ArgumentKind::Word: checkWord(argument); return;
        case syntax::ArgumentKind::Splat: checkSplat(*argument.value); return;
        case syntax::ArgumentKind::Value: break;
    }
    auto const type = infer(*argument.value);
    auto const plain = _aliases.plain(type);
    auto hint = std::string {};
    if (_unifier.kind(plain) == TermKind::List && _unifier.is(_unifier.part(plain, 0), Primitive::Str))
    {
        auto const* const name = std::get_if<syntax::Name>(&valueOf(*argument.value).node);
        hint = std::format("write ...{} to pass each element",
                           name == nullptr ? std::string { "(list)" } : name->name);
    }
    checkTextual(argument.range, type, { .what = "an argument", .hint = hint });
}

void Inferrer::checkSplat(syntax::Expr const& list)
{
    auto const needed = _unifier.make(TermKind::List, { primitive(Primitive::Str) });
    auto const actual = infer(list);
    auto const isFitting = _aliases.fit(needed, actual);
    if (isFitting)
        return;
    if (_unifier.kind(_aliases.plain(actual)) == TermKind::List)
    {
        auto write = TermWriter { _unifier };
        _errors.report(valueOf(list).range,
                       write.format("expected {}, got {}", needed, actual),
                       "convert the elements with 'map toText'");
    }
    else
    {
        _errors.mismatch(list, needed, actual, isFitting.error());
    }
    _unifier.giveUp(actual);
}

void Inferrer::checkRedirect(syntax::Redirect const& redirect)
{
    if (!redirect.target)
        return;
    auto const& target = *redirect.target;
    if (target.value)
        check(*target.value, primitive(Primitive::Str));
    checkWord(target);
    auto const severalFiles = std::ranges::find_if(target.parts, [](syntax::WordPart const& part) {
        return part.kind == syntax::WordPartKind::Glob || part.kind == syntax::WordPartKind::Braces;
    });
    if (severalFiles != target.parts.end())
        _errors.report(severalFiles->range,
                       std::format("'{}' does not stand for a file here", severalFiles->text),
                       "write the name of one file, or put it in quotes");
}

// }}}
// {{{ Stages

/// Checks what stands behind `cd`: at most one argument, and nothing that only other commands have.
void Inferrer::checkChangeDirectory(syntax::ProgramStage const& stage)
{
    constexpr auto IsSplat = [](syntax::CommandArgument const& argument) {
        return argument.kind == syntax::ArgumentKind::Splat;
    };
    auto const& arguments = stage.arguments;
    if (auto const splat = std::ranges::find_if(arguments, IsSplat); splat != arguments.end())
        _errors.report(
            splat->range, "'cd' takes one directory, not a list", "write the directory: & cd (dir)");
    else if (arguments.size() > 1)
        _errors.report(
            arguments[1].range, "'cd' takes only one directory", "if its name has spaces, put it in quotes");
    if (!stage.redirects.empty())
        _errors.report(stage.redirects.front().range,
                       "'cd' reads and prints nothing, so it cannot have a redirect",
                       "remove it");
}

/// @return Whether this is a line of the prompt, and not a file.
bool Inferrer::isTypedLine() const noexcept
{
    return _file.kind == typedtree::FileKind::Session && _file.file.name.empty();
}

/// @return Whether a command is only for the prompt, and this file is no place for it.
bool Inferrer::isRefused(BuiltinCommand const& builtin) const noexcept
{
    auto const canStand =
        isTypedLine() || (builtin.scope == CommandScope::TopLevel && _file.sources == SourceAccess::Allowed);
    return builtin.use == CommandUse::PromptOnly && !canStand;
}

/// Checks a command that only the prompt has, in a place where it can stand.
void Inferrer::checkPromptCommand(syntax::ProgramStage const& stage, BuiltinCommand const& builtin)
{
    if (auto const* const row = syntax::findRow(RewrittenCommands, builtin.name, &RewrittenCommand::name))
        _errors.report(stage.program.range,
                       std::format("'{}' is no command that '&' or '|' can run", builtin.name),
                       std::string { row->hint });
    if (!std::ranges::contains(SourceCommands, builtin.name) || stage.arguments.empty())
        return;
    auto const& file = stage.arguments.front();
    if (auto const end = endOf(file); end && !canBeSourced(*end))
        _errors.report(file.range, notSourcedMessage(builtin.name), std::string { NotSourcedHint });
}

void Inferrer::checkProgram(syntax::ProgramStage const& stage)
{
    if (auto const* const builtin = builtinCommandOf(stage))
    {
        if (builtin->name == ExitCommand && _file.kind == typedtree::FileKind::Session && !isTypedLine())
        {
            _errors.report(
                stage.program.range, std::string { NoExitInSessionFile }, std::string { InsteadOfExit });
        }
        else if (isRefused(*builtin))
        {
            auto words = std::vector<std::string> {};
            for (auto const& argument: stage.arguments)
            {
                auto& word = words.emplace_back();
                for (auto const& part: argument.parts)
                    word += part.text;
            }
            auto text = promptOnlyText(builtin->name, words).value();
            _errors.report(stage.program.range, std::move(text.message), std::move(text.hint));
        }
        else if (builtin->use == CommandUse::PromptOnly)
        {
            checkPromptCommand(stage, *builtin);
        }
        else if (builtin->name == ChangeDirectory)
        {
            checkChangeDirectory(stage);
        }
        else if (builtin->name == ReadLine)
        {
            if (auto const* const variable = variableOfRead(stage.arguments))
                _errors.report(
                    variable->range,
                    std::format("'read' does not set a variable{}", isTypedLine() ? "" : " in files"),
                    "write 'let name = (& read)?'");
        }
    }
    checkWord(stage.program);
    for (auto const& argument: stage.arguments)
        checkCommandArgument(argument);
    for (auto const& redirect: stage.redirects)
        checkRedirect(redirect);
}

bool Inferrer::isTypedAlone(syntax::Expr const& expr) const
{
    auto const& file = _file.file;
    if (_file.kind != typedtree::FileKind::Session || !file.name.empty() || file.statements.size() != 1)
        return false;
    auto const* const line = std::get_if<syntax::ExprStmt>(&file.statements.front()->node);
    return line != nullptr && line->expr->id == expr.id;
}

TermId Inferrer::checkFunctionStage(syntax::FunctionStage const& stage, StageUse use)
{
    auto const text = primitive(Primitive::Str);
    auto const result = fresh();
    check(*stage.function, _unifier.function(text, result));
    if (use == StageUse::Value)
        return result;

    auto const type = _aliases.plain(result);
    auto const isPrinted = use != StageUse::Input;
    // Such as `exit 1`, which has any type.
    if (_unifier.kind(type) == TermKind::Variable && !_unifier.isNumber(type))
        expect(type, isPrinted ? primitive(Primitive::Unit) : text);
    if (_unifier.kind(type) == TermKind::Any || _unifier.is(type, Primitive::Str)
        || (isPrinted && _unifier.is(type, Primitive::Unit))
        || (use == StageUse::Shown && _unifier.kind(type) != TermKind::Function))
        return result;

    auto write = TermWriter { _unifier };
    if (isPrinted)
        _errors.report(valueOf(*stage.function).range,
                       std::format("this function gives {}, which is not printed", write(result)),
                       "put the command in parentheses to get the value, or let the function give a text");
    else
        _errors.report(valueOf(*stage.function).range,
                       std::format("the next command reads str, but this function gives {}", write(result)),
                       "put it last, or let it give a text");
    _unifier.giveUp(result);
    return result;
}

void Inferrer::checkPipeline(syntax::CommandExpr const& node)
{
    auto programs = std::vector<syntax::ProgramStage const*> {};
    for (auto const& stage: node.stages)
        if (auto const* const program = std::get_if<syntax::ProgramStage>(&stage))
            programs.push_back(program);
    // One that is only for the prompt has been reported in a file.
    auto const isMisplaced = [&](syntax::ProgramStage const* stage) {
        auto const* const builtin = builtinCommandOf(*stage);
        if (builtin == nullptr || isRefused(*builtin)
            || syntax::findRow(RewrittenCommands, builtin->name, &RewrittenCommand::name) != nullptr)
            return false;
        auto const isFirst = stage == std::get_if<syntax::ProgramStage>(&node.stages.front());
        return (builtin->placement == CommandPlacement::OnlyStage && node.stages.size() > 1)
               || (builtin->placement == CommandPlacement::First && !isFirst);
    };
    if (auto const found = std::ranges::find_if(programs, isMisplaced); found != programs.end())
    {
        auto const& builtin = *builtinCommandOf(**found);
        if (builtin.placement == CommandPlacement::OnlyStage)
            _errors.report((*found)->program.range,
                           std::format("'{}' must be the only command of its pipeline", builtin.name),
                           "write it on a line of its own");
        else
            _errors.report((*found)->program.range,
                           std::format("'{}' reads no input", builtin.name),
                           std::format("write it first, as in {} | …", builtin.name));
    }

    // Only the shell itself can change its state, so not a process beside it.
    auto const changesShell = [&](syntax::ProgramStage const* stage) {
        auto const* const builtin = builtinCommandOf(*stage);
        return builtin != nullptr && builtin->placement != CommandPlacement::Anywhere;
    };
    if (node.placement == syntax::JobPlacement::Background)
        if (auto const found = std::ranges::find_if(programs, changesShell); found != programs.end())
            _errors.report((*found)->program.range,
                           std::format("'{}' cannot run in the background", builtinCommandOf(**found)->name),
                           "leave out the '&' behind it");

    // One that is only for the prompt has been reported in a file, and cannot see them in a line.
    auto const canSeeVariables = [&](syntax::ProgramStage const* stage) {
        auto const* const builtin = builtinCommandOf(*stage);
        return builtin == nullptr || isRefused(*builtin)
               || std::ranges::contains(ProgramRunners, builtin->name);
    };
    if (!node.env.empty() && std::ranges::none_of(programs, canSeeVariables))
        _errors.report(
            node.env.front().range,
            std::format("no command here can see '{}', since all are built in", node.env.front().name),
            "remove it, or run an external program");
}

// }}}

void Inferrer::visit(syntax::Expr const& expr, syntax::WordList const& node, TermId expected)
{
    for (auto const& word: node.words)
        checkCommandArgument(word);
    give(expr, expected, _unifier.make(TermKind::List, { primitive(Primitive::Str) }));
}

void Inferrer::visit(syntax::Expr const& expr, syntax::CommandExpr const& node, TermId expected)
{
    auto const errorsBefore = _errors.count();
    auto& place = _result.commands.at(expr.id);
    for (auto const& variable: node.env)
    {
        auto const type = infer(*variable.value);
        // A parameter without a type is a text here.
        if (auto const plain = _aliases.plain(type);
            _unifier.kind(plain) == TermKind::Variable && !_unifier.isNumber(plain))
            expect(plain, primitive(Primitive::Str));
        checkTextual(variable.value->range, type, { .what = "the value of a variable", .hint = "" });
    }
    if (node.input)
        check(*node.input, primitive(Primitive::Str));
    checkPipeline(node);
    // What the last stage gives.
    auto value = primitive(Primitive::Str);
    for (auto const& stage: node.stages)
    {
        if (auto const* const program = std::get_if<syntax::ProgramStage>(&stage))
        {
            checkProgram(*program);
            continue;
        }
        auto const isLast = &stage == &node.stages.back();
        auto const useOfPrinted = isTypedAlone(expr) ? StageUse::Shown : StageUse::Printed;
        auto const useOfLast = place == CommandPlace::Value ? StageUse::Value : useOfPrinted;
        auto const type =
            checkFunctionStage(std::get<syntax::FunctionStage>(stage), isLast ? useOfLast : StageUse::Input);
        if (!isLast)
            continue;
        value = type;
        auto const plain = _aliases.plain(type);
        auto const isPrinted = _unifier.kind(plain) == TermKind::Any || _unifier.is(plain, Primitive::Str)
                               || _unifier.is(plain, Primitive::Unit);
        // The prompt shows the value of the whole then.
        if (useOfLast == StageUse::Shown && !isPrinted)
            place = CommandPlace::Value;
    }

    // What is wrong in it can be the reason why it does not fit to what is around it.
    if (_errors.count() > errorsBefore)
    {
        giveUp(expr, expected);
        return;
    }

    // A `try` or a `finally` does not run at another time than what is around it.
    auto const around = std::ranges::find_if(_exits | std::views::reverse, [](Exit const& exit) {
        return exit.kind != ExitKind::Try && exit.kind != ExitKind::Cleanup;
    });
    if (around->kind == ExitKind::Nothing)
    {
        _errors.report(
            expr.range, std::format("a command cannot run in {}", around->name), "run it in a function");
        giveUp(expr, expected);
        return;
    }

    auto const error = _unifier.named({ .module = std::string { BuiltinModule }, .name = "Error" }, {});
    auto const captured = _unifier.make(TermKind::Result, { value, error });
    auto const printed = _unifier.make(TermKind::Result, { primitive(Primitive::Unit), error });
    switch (place)
    {
        case CommandPlace::Value: give(expr, expected, captured); return;
        case CommandPlace::Result: giveResult(expr, expected, printed, captured); return;
        case CommandPlace::Statement: leaveOnFailure(expr, expected, printed); return;
    }
}

void Inferrer::giveResult(syntax::Expr const& expr, TermId expected, TermId printed, TermId captured)
{
    if (_aliases.fit(expected, printed))
        return;
    auto write = TermWriter { _unifier };
    auto message =
        write.format("a command that ends a function gives {}, but {} is needed", printed, expected);
    auto const isCaptureNeeded = _aliases.fit(expected, captured).has_value();
    auto hint = std::string { MatchInstead };
    if (isCaptureNeeded)
        hint = "put the command in parentheses to get what it prints";
    else if (canGiveResult())
        hint = std::format("let the function give {}, or {}", write(printed), MatchInstead);
    _errors.report(expr.range, std::move(message), std::move(hint));
    giveUp(expr, expected);
}

void Inferrer::leaveOnFailure(syntax::Expr const& expr, TermId expected, TermId printed)
{
    auto const& exit = _exits.back();
    if (exit.kind == ExitKind::Cleanup)
    {
        _errors.report(expr.range,
                       std::format("nothing handles a failing command in {}", exit.name),
                       std::string { MatchInstead });
        giveUp(expr, expected);
        return;
    }
    if (leaveWith(
            expr, printed, exit, { .what = "a failing command", .hint = MatchInstead, .result = "a result" }))
        give(expr, expected, primitive(Primitive::Unit));
    else
        giveUp(expr, expected);
}

} // namespace endo::frontend
