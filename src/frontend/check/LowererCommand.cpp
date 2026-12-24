// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <variant>

#include <frontend/check/CommandPlaces.hpp>
#include <frontend/check/CommandWords.hpp>
#include <frontend/check/Lowerer.hpp>
#include <frontend/check/TypeErrors.hpp>
#include <frontend/syntax/Table.hpp>

/// Commands: their words, redirects and pipes, and the functions between them.
namespace endo::frontend
{

using typedtree::Primitive;

// {{{ What a command is made of

/// A command that is being lowered.
struct Lowerer::Pipeline
{
    std::span<syntax::Stage const> stages;             ///< All of its stages.
    std::vector<typedtree::CommandVariable> variables; ///< Its variables; all its programs see them.
    typedtree::CommandMode mode {};                    ///< Where the output of the last stage goes.
    typedtree::CommandPlacement placement {};          ///< Whether the program waits for it.
    TypeId type {};                                    ///< The type of the whole.
    SourceRange range;                                 ///< The place of the whole.
    bool areVariablesUsed = false;                     ///< Whether a node has the values of the variables.
};

/// Something that is computed before a command starts. It becomes one argument or, by braces, several.
struct Lowerer::Operand
{
    SourceRange range;                                       ///< Where it stands.
    syntax::ArgumentKind kind = syntax::ArgumentKind::Value; ///< What it is in the source.
    std::optional<ExpandedWords> words;                      ///< For a word: what it stands for.
    std::vector<ExprId> computed;                  ///< The values of the computed parts of the words.
    std::vector<typedtree::CommandArgument> parts; ///< What it becomes, one or more.
    std::size_t slot = 0; ///< The place of its first part among those of all operands.
};

/// A stage with the numbers of its operands.
struct Lowerer::StagePlan
{
    /// A redirect of the source.
    struct Target
    {
        syntax::Redirect const* redirect;   ///< The redirect.
        std::optional<std::size_t> operand; ///< The name of the file.
    };

    syntax::ProgramStage const* stage;  ///< The stage.
    std::optional<std::size_t> program; ///< The name of an external program.
    std::vector<std::size_t> arguments; ///< Its arguments.
    std::vector<Target> targets;        ///< Its redirects.
};

/// The operands of a command and where each one belongs.
struct Lowerer::CommandPlan
{
    /// In the order in which they are written, which is the order in which they are computed. The values of
    /// the variables come first, then the input.
    std::vector<Operand> operands;
    std::vector<StagePlan> stages; ///< The stages.
    std::size_t valueCount = 0;    ///< How many operands stand in front of those of the stages.
};

namespace
{
    /// What a redirect is in the tree.
    struct RedirectRow
    {
        syntax::RedirectKind source {};
        typedtree::RedirectKind tree {};
        bool isForErrorsToo = false; ///< Whether an ErrorsToOutput follows it.
    };

    constexpr auto RedirectRows = std::to_array<RedirectRow>({
        { .source = syntax::RedirectKind::Input, .tree = typedtree::RedirectKind::Input },
        { .source = syntax::RedirectKind::Output, .tree = typedtree::RedirectKind::Output },
        { .source = syntax::RedirectKind::AppendOutput, .tree = typedtree::RedirectKind::AppendOutput },
        { .source = syntax::RedirectKind::Errors, .tree = typedtree::RedirectKind::Errors },
        { .source = syntax::RedirectKind::AppendErrors, .tree = typedtree::RedirectKind::AppendErrors },
        { .source = syntax::RedirectKind::Both,
          .tree = typedtree::RedirectKind::Output,
          .isForErrorsToo = true },
        { .source = syntax::RedirectKind::AppendBoth,
          .tree = typedtree::RedirectKind::AppendOutput,
          .isForErrorsToo = true },
        { .source = syntax::RedirectKind::ErrorsToOutput, .tree = typedtree::RedirectKind::ErrorsToOutput },
        { .source = syntax::RedirectKind::OutputToErrors, .tree = typedtree::RedirectKind::OutputToErrors },
    });

    [[nodiscard]] SourceRange rangeOf(syntax::Stage const& stage)
    {
        return std::visit([](auto const& node) { return node.range; }, stage);
    }

    /// @return The place from the start of one to the end of the other.
    [[nodiscard]] SourceRange spanning(SourceRange first, SourceRange last)
    {
        return {
            .line = first.line, .column = first.column, .endLine = last.endLine, .endColumn = last.endColumn
        };
    }

    [[nodiscard]] bool isFunction(syntax::Stage const& stage)
    {
        return std::holds_alternative<syntax::FunctionStage>(stage);
    }
} // namespace

TypeId Lowerer::resultWithError(TypeId ok)
{
    auto const error = _tree.types().intern(
        typedtree::NamedType { .module = std::string { BuiltinModule }, .name = "Error" });
    return _tree.types().intern(typedtree::ResultType { .ok = ok, .error = error });
}

ExprId Lowerer::again(ExprId constant)
{
    auto const known = _tree.expr(constant);
    return add(known.kind, known.type, known.range, known.children);
}

// }}}
// {{{ Pipelines

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::CommandExpr const& node, Position /*position*/)
{
    auto const place = _file.commands.at(expr.id);
    auto const isStatement = place == CommandPlace::Statement;
    auto pipeline = Pipeline {
        .stages = node.stages,
        .variables = {},
        .mode =
            place == CommandPlace::Value ? typedtree::CommandMode::Capture : typedtree::CommandMode::Print,
        .placement = node.placement == syntax::JobPlacement::Background
                         ? typedtree::CommandPlacement::Background
                         : typedtree::CommandPlacement::Foreground,
        .type = isStatement ? resultWithError(_unit) : typeOf(expr),
        .range = expr.range,
    };
    // If there are several commands, the values are computed before the first one starts.
    auto const isDivided = std::ranges::any_of(node.stages, isFunction);
    auto before = std::vector<ExprId> {};
    for (auto const& variable: node.env)
    {
        auto value = textOf(*variable.value);
        if (isDivided)
            computeBefore(value, before);
        pipeline.variables.push_back({ .name = variable.name, .range = variable.range, .value = value });
    }
    // A here-document or here-string, which only a typed line has. It is computed behind the variables.
    auto input = std::optional<typedtree::CommandInput> {};
    if (node.input)
        input = typedtree::CommandInput { .range = node.input->range, .text = lower(*node.input) };
    auto const result = behind(std::move(before), stagesFrom(pipeline, 0, input));
    return isStatement ? valueOrExit(result, expr.range) : result;
}

ExprId Lowerer::stagesFrom(Pipeline& pipeline,
                           std::size_t first,
                           std::optional<typedtree::CommandInput> input)
{
    auto const stages = pipeline.stages.subspan(first);
    auto const programs =
        stages.first(static_cast<std::size_t>(std::ranges::find_if(stages, isFunction) - stages.begin()));
    if (programs.size() == stages.size())
        return command(pipeline, programs, input, pipeline.mode, pipeline.type);

    auto const range = pipeline.range;
    auto const text = primitive(Primitive::Str);
    auto const captured = resultWithError(text);
    auto const output = command(pipeline, programs, input, typedtree::CommandMode::Capture, captured);
    auto const local = newLocal(text);
    auto const isOk = casePattern(captured, WrappedCase::Value, local, range);

    // Functions next to each other pass on their values.
    auto value = localAt(local, range);
    auto next = first + programs.size();
    auto place = SourceRange {};
    while (next < pipeline.stages.size() && isFunction(pipeline.stages[next]))
    {
        auto const& stage = std::get<syntax::FunctionStage>(pipeline.stages[next]);
        value = callStage(stage, value);
        place = stage.range;
        ++next;
    }
    auto const isLast = next == pipeline.stages.size();
    if (!isLast || (pipeline.mode == typedtree::CommandMode::Print && isText(_tree.expr(value).type)))
        value = withLineEnd(value, place);
    if (isLast && _tree.expr(value).type != *contentOf(pipeline.type, WrappedCase::Value))
        value = callBuiltin("print", { text }, { value }, _unit, place, Position::Inner);
    auto const body =
        isLast ? add(typedtree::CaseExpr { "Ok" }, pipeline.type, range, { value })
               : stagesFrom(pipeline, next, typedtree::CommandInput { .range = place, .text = value });

    auto const error = newLocal(*contentOf(captured, WrappedCase::Other));
    auto const isError = casePattern(captured, WrappedCase::Other, error, range);
    auto const failed = add(typedtree::CaseExpr { "Error" }, pipeline.type, range, { localAt(error, range) });
    return add(typedtree::MatchExpr { {
                   { .pattern = isOk, .guard = {}, .body = body },
                   { .pattern = isError, .guard = {}, .body = failed },
               } },
               pipeline.type,
               range,
               { output });
}

ExprId Lowerer::callStage(syntax::FunctionStage const& stage, ExprId text)
{
    auto const type = resultOf(typeOf(*stage.function), 1);
    auto application = applicationOf(*stage.function);
    give(application, text);
    // The text is there before the function is computed.
    std::ranges::rotate(application.given, application.given.end() - 1);
    return finish(std::move(application), type, valueOf(*stage.function).range, Position::Inner);
}

ExprId Lowerer::withLineEnd(ExprId text, SourceRange range)
{
    return callBuiltin("Command.endLine", {}, { text }, primitive(Primitive::Str), range, Position::Inner);
}

// }}}
// {{{ One command

ExprId Lowerer::textOf(syntax::Expr const& expr)
{
    return toText(lower(expr), valueOf(expr).range, Position::Inner);
}

Lowerer::Operand Lowerer::operandOf(syntax::CommandArgument const& argument)
{
    auto operand =
        Operand { .range = argument.range, .kind = argument.kind, .words = {}, .computed = {}, .parts = {} };
    if (argument.kind != syntax::ArgumentKind::Word)
    {
        auto const value = argument.isList() ? lower(*argument.value) : textOf(*argument.value);
        operand.parts.push_back({ .value = value, .pattern = {} });
        return operand;
    }

    auto const text = primitive(Primitive::Str);
    // areWordsCorrect() has looked at all words.
    operand.words = expandWord(argument).value();
    for (auto const& part: operand.words->computed)
    {
        if (auto const* const hole = std::get_if<syntax::Expr const*>(&part))
        {
            operand.computed.push_back(textOf(**hole));
            continue;
        }
        auto const user = add(typedtree::StringExpr { std::get<HomeOf>(part).user }, text, argument.range);
        operand.computed.push_back(
            callBuiltin("Command.home", {}, { user }, text, argument.range, Position::Inner));
    }
    return operand;
}

void Lowerer::assemble(Operand& operand)
{
    if (!operand.words)
        return;
    auto const text = primitive(Primitive::Str);
    auto isUsed = std::vector<bool>(operand.computed.size());
    for (auto const& word: operand.words->words)
    {
        auto const isPattern = word.use == ArgumentUse::Pattern;
        auto value = std::optional<ExprId> {};
        for (auto const& fragment: word.fragments)
        {
            auto part = ExprId {};
            if (auto const* const written = std::get_if<std::string>(&fragment))
            {
                part = add(typedtree::StringExpr { *written }, text, operand.range);
            }
            else
            {
                auto const index = std::get<std::size_t>(fragment);
                // Each node has one place in the tree.
                part = isUsed[index] ? again(operand.computed[index]) : operand.computed[index];
                isUsed[index] = true;
                if (isPattern)
                    part = callBuiltin("Command.quote", {}, { part }, text, operand.range, Position::Inner);
            }
            value = value ? callBuiltin("concat", {}, { *value, part }, text, operand.range, Position::Inner)
                          : part;
        }
        if (!value)
            value = add(typedtree::StringExpr {}, text, operand.range);
        auto const pattern =
            isPattern ? std::optional { typedtree::CommandPattern { operand.range } } : std::nullopt;
        operand.parts.push_back({ .value = *value, .pattern = pattern });
    }
}

typedtree::CommandArgument Lowerer::forBuiltinCommand(Operand const& operand, std::size_t index)
{
    auto argument = operand.parts[index];
    auto const mark = [&](CalledFunction function) {
        auto const type = _tree.expr(argument.value).type;
        argument.value = callBuiltin(function, {}, { argument.value }, type, operand.range, Position::Inner);
    };
    if (operand.slot + 1 != 0) return argument; // RED
    switch (operand.kind)
    {
        case syntax::ArgumentKind::Word:
            if (isData(operand.words->words[index]))
                mark("Command.data");
            break;
        case syntax::ArgumentKind::Value: mark("Command.data"); break;
        case syntax::ArgumentKind::Words: mark("Command.dataWords"); break;
        case syntax::ArgumentKind::Splat: break;
    }
    return argument;
}

void Lowerer::arrange(CommandPlan& plan, std::vector<ExprId>& before)
{
    auto& operands = plan.operands;
    auto const isCopied = [](Operand const& operand) {
        return operand.words && operand.words->words.size() > 1;
    };
    auto const isComputed = [&](ExprId expr) {
        return !usesOfConstant(expr);
    };
    auto const isBound = std::ranges::any_of(operands, [&](Operand const& operand) {
        return isCopied(operand) && std::ranges::any_of(operand.computed, isComputed);
    });
    for (auto& operand: operands)
    {
        if (isBound && isCopied(operand))
            for (auto& value: operand.computed)
                computeBefore(value, before);
        assemble(operand);
        if (isBound && !isCopied(operand))
            computeBefore(operand.parts.front().value, before);
    }

    // In the tree the redirects stand behind the arguments, and the operands are computed in that order.
    auto slot = std::size_t { 0 };
    auto const place = [&](std::size_t operand) {
        operands[operand].slot = std::exchange(slot, slot + operands[operand].parts.size());
    };
    std::ranges::for_each(std::views::iota(std::size_t { 0 }, plan.valueCount), place);
    for (auto const& stage: plan.stages)
    {
        if (stage.program)
            place(*stage.program);
        std::ranges::for_each(stage.arguments, place);
        for (auto const& target: stage.targets)
            if (target.operand)
                place(*target.operand);
    }
    auto given = std::vector<Given> {};
    for (auto const& operand: operands)
        for (auto const index: std::views::iota(std::size_t { 0 }, operand.parts.size()))
            given.push_back({ .value = operand.parts[index].value, .slot = operand.slot + index });
    keepOrder(given, before);
    auto moved = given.begin();
    for (auto& operand: operands)
        for (auto& part: operand.parts)
            part.value = (moved++)->value;
}

Lowerer::CommandPlan Lowerer::planOf(Pipeline& pipeline,
                                     std::span<syntax::Stage const> stages,
                                     std::optional<typedtree::CommandInput> const& input)
{
    auto result = CommandPlan {};
    auto& operands = result.operands;
    auto const addValue = [&](ExprId value, SourceRange range) {
        operands.push_back(
            { .range = range, .words = {}, .computed = {}, .parts = { { .value = value, .pattern = {} } } });
    };
    auto const addArgument = [&](syntax::CommandArgument const& argument) {
        operands.push_back(operandOf(argument));
        return operands.size() - 1;
    };
    for (auto const& variable: pipeline.variables)
        addValue(pipeline.areVariablesUsed ? again(variable.value) : variable.value, variable.range);
    pipeline.areVariablesUsed = true;
    if (input)
        addValue(input->text, input->range);

    result.valueCount = operands.size();
    for (auto const& each: stages)
    {
        auto const& stage = std::get<syntax::ProgramStage>(each);
        auto& plan = result.stages.emplace_back(&stage);
        if (builtinCommandOf(stage) == nullptr)
            plan.program = addArgument(stage.program);
        // Redirects can stand between the arguments.
        auto redirects = std::span { stage.redirects };
        auto const addRedirects = [&](std::size_t count) {
            for (auto const& redirect: redirects.first(count))
                plan.targets.push_back({ .redirect = &redirect,
                                         .operand = redirect.target
                                                        ? std::optional { addArgument(*redirect.target) }
                                                        : std::nullopt });
            redirects = redirects.subspan(count);
        };
        for (auto const& argument: stage.arguments)
        {
            auto const isBehind = [&](syntax::Redirect const& redirect) {
                return redirect.range > argument.range;
            };
            addRedirects(
                static_cast<std::size_t>(std::ranges::find_if(redirects, isBehind) - redirects.begin()));
            plan.arguments.push_back(addArgument(argument));
        }
        addRedirects(redirects.size());
    }
    return result;
}

ExprId Lowerer::command(Pipeline& pipeline,
                        std::span<syntax::Stage const> stages,
                        std::optional<typedtree::CommandInput> input,
                        typedtree::CommandMode mode,
                        TypeId type)
{
    auto plan = planOf(pipeline, stages, input);
    auto& operands = plan.operands;
    auto before = std::vector<ExprId> {};
    arrange(plan, before);

    // The node itself.
    auto node = typedtree::CommandExpr { .mode = mode,
                                         .placement = pipeline.placement,
                                         .variables = pipeline.variables,
                                         .input = input,
                                         .stages = {} };
    auto const valueOfOperand = [&](std::size_t operand) {
        return operands[operand].parts.front().value;
    };
    for (auto const index: std::views::iota(std::size_t { 0 }, node.variables.size()))
        node.variables[index].value = valueOfOperand(index);
    if (node.input)
        node.input->text = valueOfOperand(node.variables.size());
    for (auto const& planned: plan.stages)
    {
        auto stage = typedtree::CommandStage {
            .runs = {}, .range = planned.stage->range, .arguments = {}, .redirects = {}
        };
        if (planned.program)
        {
            stage.runs = typedtree::ExternalProgram { valueOfOperand(*planned.program) };
        }
        else
        {
            auto const& name = builtinCommandOf(*planned.stage)->name;
            stage.runs = typedtree::BuiltinCommand { std::string { name } };
            if (!std::ranges::contains(_tree.usedCommands(), name))
                _tree.useCommand(std::string { name });
        }
        // The marks are the last thing, so that no value that is computed earlier takes one along.
        for (auto const number: planned.arguments)
        {
            auto const& operand = operands[number];
            for (auto const index: std::views::iota(std::size_t { 0 }, operand.parts.size()))
                stage.arguments.push_back(planned.program ? operand.parts[index]
                                                          : forBuiltinCommand(operand, index));
        }
        for (auto const& [redirect, operand]: planned.targets)
        {
            auto const& row = *syntax::findRow(RedirectRows, redirect->kind, &RedirectRow::source);
            auto const target = operand ? std::optional { valueOfOperand(*operand) } : std::nullopt;
            stage.redirects.push_back({ .kind = row.tree, .range = redirect->range, .target = target });
            if (row.isForErrorsToo)
                stage.redirects.push_back({ .kind = typedtree::RedirectKind::ErrorsToOutput,
                                            .range = redirect->range,
                                            .target = {} });
        }
        node.stages.push_back(std::move(stage));
    }
    auto const isFirst = stages.data() == pipeline.stages.data();
    auto const range = spanning(isFirst ? pipeline.range : rangeOf(stages.front()), rangeOf(stages.back()));
    return behind(std::move(before), add(std::move(node), type, range));
}

// }}}
// {{{ Words without a command

ExprId Lowerer::visit(syntax::Expr const& expr, syntax::WordList const& node, Position position)
{
    // They are computed as the arguments of a command.
    auto plan = CommandPlan {};
    auto& stage = plan.stages.emplace_back(nullptr);
    for (auto const& word: node.words)
    {
        stage.arguments.push_back(plan.operands.size());
        plan.operands.push_back(operandOf(word));
    }
    auto before = std::vector<ExprId> {};
    arrange(plan, before);

    auto const text = primitive(Primitive::Str);
    auto const type = typeOf(expr);
    auto lists = std::vector<ExprId> {};
    auto single = std::vector<ExprId> {};
    auto const endList = [&] {
        if (!single.empty())
            lists.push_back(add(typedtree::ListExpr {}, type, expr.range, std::exchange(single, {})));
    };
    for (auto const& [word, operand]: std::views::zip(node.words, plan.operands))
        for (auto const& part: operand.parts)
        {
            auto const isList = word.isList();
            if (!isList && !part.pattern)
            {
                single.push_back(part.value);
                continue;
            }
            endList();
            // Without a match, the whole part of the line fails, as a command does.
            lists.push_back(isList ? part.value
                                   : valueOrExit(callBuiltin("Prompt.expand",
                                                             {},
                                                             { part.value },
                                                             resultWithError(type),
                                                             word.range,
                                                             Position::Inner),
                                                 word.range));
        }
    endList();
    if (lists.size() == 1)
        return behind(std::move(before), lists.front());
    auto const listOfLists = _tree.types().intern(typedtree::ListType { type });
    auto const all = add(typedtree::ListExpr {}, listOfLists, expr.range, std::move(lists));
    return behind(std::move(before), callBuiltin("flatten", { text }, { all }, type, expr.range, position));
}

// }}}

} // namespace endo::frontend
