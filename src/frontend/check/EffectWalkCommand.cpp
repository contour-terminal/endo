// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/CommandPlaces.hpp>
#include <frontend/check/CommandWords.hpp>
#include <frontend/check/EffectWalk.hpp>
#include <frontend/syntax/LostNames.hpp>
#include <frontend/syntax/Table.hpp>

/// Commands, properties, and what ends a block.
namespace endo::frontend
{

namespace
{
    using typedtree::Effect;
    using typedtree::EffectSet;

    // {{{ Tables

    /// What a redirect does.
    struct RedirectRow
    {
        syntax::RedirectKind kind {}; ///< The redirect.
        EffectSet effects;            ///< Its effects.
    };

    constexpr auto RedirectRows = std::to_array<RedirectRow>({
        { .kind = syntax::RedirectKind::Input, .effects = { Effect::FsRead } },
        { .kind = syntax::RedirectKind::Output, .effects = { Effect::FsWrite } },
        { .kind = syntax::RedirectKind::AppendOutput, .effects = { Effect::FsWrite } },
        { .kind = syntax::RedirectKind::Errors, .effects = { Effect::FsWrite } },
        { .kind = syntax::RedirectKind::AppendErrors, .effects = { Effect::FsWrite } },
        { .kind = syntax::RedirectKind::Both, .effects = { Effect::FsWrite } },
        { .kind = syntax::RedirectKind::AppendBoth, .effects = { Effect::FsWrite } },
        { .kind = syntax::RedirectKind::ErrorsToOutput, .effects = {} },
        // What would have been captured is written to the terminal.
        { .kind = syntax::RedirectKind::OutputToErrors, .effects = { Effect::Console } },
        { .kind = syntax::RedirectKind::HereText, .effects = {} },
    });

    /// Some long options; the rest is empty.
    using LongOptions = std::array<std::string_view, 7>;

    /// A built-in command that reads its input, which is the terminal if nothing else is given. Those that
    /// have the effect `console` anyway are not listed.
    struct InputRow
    {
        std::string_view command; ///< The command.
        /// How many words that are no options it needs to read files instead; nothing if it always reads its
        /// input.
        std::optional<std::size_t> words;
        std::string_view flags;     ///< The letters of its options without a value.
        std::string_view valued;    ///< The letters of those whose value can be the next word.
        LongOptions longFlags = {}; ///< Its long options without a value.
    };

    /// An option that is missing here counts as one that may take the next word, so the command may read the
    /// terminal.
    constexpr auto InputRows = std::to_array<InputRow>({
        { .command = "cat",
          .words = 1,
          .flags = "nbsETA",
          .valued = "rcR",
          .longFlags = { "--number",
                         "--number-nonblank",
                         "--squeeze-blank",
                         "--show-ends",
                         "--show-tabs",
                         "--show-all",
                         "--raw" } },
        { .command = "cut", .words = 1, .flags = "", .valued = "dfc" },
        { .command = "grep",
          .words = 2, // The first one is what it looks for.
          .flags = "FEiwxclLnovqsrRHhI",
          .valued = "eABCm",
          .longFlags = { "--color", "--colour", "--recursive", "--quiet", "--silent" } },
        { .command = "head", .words = 1, .flags = "", .valued = "n" },
        { .command = "sort", .words = 1, .flags = "rnu", .valued = "k" },
        { .command = "tail", .words = 1, .flags = "f", .valued = "n" },
        { .command = "tee", .words = {}, .flags = "", .valued = "" },
        { .command = "tr", .words = {}, .flags = "", .valued = "" },
        { .command = "uniq", .words = 1, .flags = "cdi", .valued = "" },
        { .command = "wc", .words = 1, .flags = "lwc", .valued = "" },
    });

    // }}}
    static_assert(RedirectRows.size() == std::to_underlying(syntax::RedirectKind::HereText) + 1);

    // {{{ Words

    /// What a word is to a command.
    enum class WordRole : uint8_t
    {
        Name,   ///< No option, such as the name of a file.
        Option, ///< It is written with a `-` in front.
        Input,  ///< A `-` that is written, which stands for the input; or it may be one.
        Names,  ///< Any number of names, also none: what a `$NAME` or `$(command)` alone gives.
    };

    /// A word with its role.
    struct Word
    {
        WordRole role {};
        std::string option; ///< The text of an Option.
    };

    /// A word that starts with a computed value is data: never an option, nor a `-` that stands for the input
    /// (decision R159). This rests on the engine, which has to give it to a built-in command as if it stood
    /// behind a `--`.
    [[nodiscard]] Word wordFrom(ExpandedWord const& word)
    {
        auto const* const text =
            word.fragments.empty() ? nullptr : std::get_if<std::string>(&word.fragments.front());
        // A pattern gives at least one name, or the command does not run. Such a name never starts with a
        // `-`.
        if (text == nullptr || word.use == ArgumentUse::Pattern || !text->starts_with('-'))
            return { .role = WordRole::Name, .option = {} };
        // `-{x}` is a `-` too if the value is empty, and which option it is otherwise is not known.
        auto const isKnown = word.fragments.size() == 1 && *text != "-";
        return isKnown ? Word { .role = WordRole::Option, .option = *text }
                       : Word { .role = WordRole::Input, .option = {} };
    }

    /// @param arguments Arguments without a `...list`.
    [[nodiscard]] std::vector<Word> wordsOf(std::span<syntax::CommandArgument const> arguments)
    {
        auto words = std::vector<Word> {};
        for (auto const& argument: arguments)
        {
            if (argument.kind != syntax::ArgumentKind::Word)
            {
                auto const role = argument.isList() ? WordRole::Names : WordRole::Name;
                words.push_back({ .role = role, .option = {} });
                continue;
            }
            // areWordsCorrect() reports what is wrong with a word. Such a one can be anything.
            if (auto const expanded = expandWord(argument))
                words.append_range(expanded->words | std::views::transform(wordFrom));
            else
                words.push_back({ .role = WordRole::Input, .option = {} });
        }
        return words;
    }

    /// Whether a word is the value of what stands in front of it.
    enum class ValueOfOption : uint8_t
    {
        No,
        Maybe,
        Yes,
    };

    /// @param option An option as it is written.
    /// @return Whether the next word is its value.
    [[nodiscard]] ValueOfOption takesNext(InputRow const& row, std::string_view option)
    {
        if (option.starts_with("--"))
            return option.contains('=') || std::ranges::contains(row.longFlags, option)
                       ? ValueOfOption::No
                       : ValueOfOption::Maybe;
        // The first letter that takes a value has the rest of the word, if there is one.
        auto const letters = option.substr(1);
        auto const other = letters.find_first_not_of(row.flags);
        if (other == std::string_view::npos)
            return ValueOfOption::No;
        if (!row.valued.contains(letters[other]))
            return ValueOfOption::Maybe;
        return other + 1 == letters.size() ? ValueOfOption::Yes : ValueOfOption::No;
    }

    /// @param stage The first stage of a command, a built-in one.
    /// @return Whether it can read the terminal. In doubt it does.
    [[nodiscard]] bool canReadTerminal(syntax::ProgramStage const& stage, BuiltinCommand const& command)
    {
        auto const* const row = syntax::findRow(InputRows, command.name, &InputRow::command);
        if (row == nullptr
            || std::ranges::contains(stage.redirects, syntax::RedirectKind::Input, &syntax::Redirect::kind))
            return false;
        // A list passes options along, so each of its elements can also be a `-`, and there may be none.
        if (!row->words
            || std::ranges::contains(
                stage.arguments, syntax::ArgumentKind::Splat, &syntax::CommandArgument::kind))
            return true;

        auto names = std::size_t { 0 };
        auto next = ValueOfOption::No;
        auto areOptionsOver = false;
        for (auto const& word: wordsOf(stage.arguments))
        {
            auto const isValue = std::exchange(next, ValueOfOption::No);
            if (word.role == WordRole::Names)
            {
                // There may be none, and then what stands behind them can be the value.
                next = isValue == ValueOfOption::No ? ValueOfOption::No : ValueOfOption::Maybe;
                continue;
            }
            if (isValue == ValueOfOption::Yes)
                continue;
            if (word.role == WordRole::Input)
                return true;
            if (word.role == WordRole::Option && !areOptionsOver)
            {
                areOptionsOver = word.option == "--" && isValue == ValueOfOption::No;
                next = areOptionsOver ? ValueOfOption::No : takesNext(*row, word.option);
                continue;
            }
            if (isValue == ValueOfOption::No)
                ++names;
        }
        return names < *row->words;
    }

    /// @return The name of a program as a message shows it, without what is computed.
    [[nodiscard]] std::string nameOf(syntax::CommandArgument const& program)
    {
        auto name = std::string {};
        for (auto const& part: program.parts)
        {
            auto const* const literal =
                part.value ? std::get_if<syntax::StringLit>(&part.value->node) : nullptr;
            if (part.kind == syntax::WordPartKind::Home)
                name += '~';
            name += literal == nullptr ? part.text : literal->value;
        }
        return name;
    }

    // }}}
} // namespace

// {{{ Commands

void EffectWalk::walkArgument(syntax::CommandArgument const& argument)
{
    for (auto const& part: argument.parts)
    {
        if (part.matching == syntax::FileMatching::Possible)
            countEffects({ Effect::FsRead }, CauseKind::Pattern, {}, part.range);
        if (part.kind == syntax::WordPartKind::Home)
            countEffects({ Effect::Env }, CauseKind::Home, {}, part.range);
        walkIfAny(part.value);
    }
    walkIfAny(argument.value);
}

EffectSet EffectWalk::walkProgram(syntax::ProgramStage const& stage, StagePlace place)
{
    auto const* const builtin = builtinCommandOf(stage);
    auto effects = builtin == nullptr ? EffectSet { Effect::Process } : builtin->effects;
    if (builtin != nullptr && place == StagePlace::First && canReadTerminal(stage, *builtin))
        effects = effects | EffectSet { Effect::Console };
    countEffects(effects, CauseKind::Command, frontend::nameOf(stage.program), stage.range);

    walkArgument(stage.program);
    for (auto const& argument: stage.arguments)
        walkArgument(argument);
    for (auto const& redirect: stage.redirects)
    {
        if (auto const* const row = syntax::findRow(RedirectRows, redirect.kind, &RedirectRow::kind))
            countEffects(row->effects, CauseKind::Redirect, {}, redirect.range);
        if (redirect.target)
            walkArgument(*redirect.target);
    }
    return effects;
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& expr, syntax::CommandExpr const& node)
{
    for (auto const& variable: node.env)
        walkIfAny(variable.value);
    walkIfAny(node.input);
    // It becomes one of the jobs of the session, which its process does not tell.
    if (node.placement == syntax::JobPlacement::Background)
        countEffects({ Effect::Process, Effect::State }, CauseKind::Command, {}, expr.range);
    auto last = PlainShape;
    auto ofPrograms = EffectSet {};
    for (auto const& stage: node.stages)
    {
        last = PlainShape;
        if (auto const* const function = std::get_if<syntax::FunctionStage>(&stage))
        {
            last =
                pass(walk(*function->function), { PlainShape, function->range }, *function->function).shape;
            continue;
        }
        // With a text for the input, not even the first stage reads the terminal.
        auto const isFirst = &stage == &node.stages.front() && node.input == nullptr;
        auto const place = isFirst ? StagePlace::First : StagePlace::Later;
        ofPrograms = ofPrograms | walkProgram(std::get<syntax::ProgramStage>(stage), place);
    }
    // An external program can print anyway.
    auto const known = _file.commands.find(expr.id);
    auto const isCaptured = known != _file.commands.end() && known->second == CommandPlace::Value;
    if (!isCaptured && !ofPrograms.contains(Effect::Process))
        countEffects({ Effect::Console }, CauseKind::Prints, {}, expr.range);
    return { .shape = _shapes.make(ShapeKind::Result, { last, PlainShape }) };
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& /*expr*/, syntax::WordList const& node)
{
    for (auto const& word: node.words)
        walkArgument(word);
    return {}; // Its elements are texts.
}

// }}}
// {{{ Properties

EffectWalk::Value EffectWalk::readOwnProperty(syntax::NodeId node,
                                              typedtree::BindingId binding,
                                              SourceRange range)
{
    auto const& name = _file.resolved.bindings[std::to_underlying(binding)].name;
    auto const& known = _topLevel[std::to_underlying(binding)];
    if (!known)
        return readUnknownProperty(node, name, range);
    auto const get = useKnown(node, *known, name, range).shape;
    count(_shapes[get].arrow, CauseKind::Property, name, range);
    return { .shape = _shapes.part(get, 1) };
}

void EffectWalk::writeOwnProperty(typedtree::BindingId binding,
                                  std::pair<ShapeId, SourceRange> const& value,
                                  syntax::Expr const& property)
{
    auto const& name = _file.resolved.bindings[std::to_underlying(binding)].name;
    auto const& known = _topLevel[std::to_underlying(binding)];
    if (!known)
    {
        writeForeignProperty(name, _shapes.notKnown(), value.first, property.range);
        return;
    }
    auto const set = useKnown(property.id, *known, name, property.range).shape;
    count(_shapes[set].arrow, CauseKind::Property, name, property.range);
    _shapes.flow(value.first, _shapes.part(set, 0), value.second);
}

EffectWalk::Value EffectWalk::readShellProperty(syntax::NodeId node, std::string name, SourceRange range)
{
    // No property that can be read holds a function.
    countEffects(ShellPropertyEffects, CauseKind::Property, std::move(name), range);
    return { .shape = _shapes.fresh(typeOf(node)) };
}

void EffectWalk::writeShellProperty(std::string const& name, ShapeId value, SourceRange range)
{
    writeForeignProperty(name, ShellPropertyEffects, value, range);
}

EffectWalk::Value EffectWalk::readImportedProperty(syntax::NodeId node,
                                                   ImportRef const& import,
                                                   SourceRange range)
{
    auto const* const known = importedName(import);
    auto const* const value = valueOf(import);
    auto const name = std::string { writtenName(import.name) };
    if (known == nullptr || value == nullptr || !value->effects)
        return readUnknownProperty(node, name, range);
    countEffects(value->effects->get ? value->effects->get->own : _shapes.notKnown(),
                 CauseKind::Property,
                 name,
                 range);
    return useKnown(node, *known, name, range);
}

EffectWalk::Value EffectWalk::readUnknownProperty(syntax::NodeId node, std::string name, SourceRange range)
{
    countEffects(_shapes.notKnown(), CauseKind::Property, std::move(name), range);
    // Nothing is lost in a value without functions.
    auto const isPlain = typeOf(node) && _shapes.fresh(typeOf(node)) == PlainShape;
    return isPlain ? Value {} : unknownValue();
}

void EffectWalk::writeImportedProperty(ImportRef const& import, ShapeId value, SourceRange range)
{
    auto const* const known = valueOf(import);
    auto const isKnown = known != nullptr && known->effects && known->effects->set;
    auto const effects = isKnown ? known->effects->set->own : _shapes.notKnown();
    countUndeclared(import, range);
    writeForeignProperty(std::string { writtenName(import.name) }, effects, value, range);
}

void EffectWalk::writeForeignProperty(std::string const& name,
                                      EffectSet effects,
                                      ShapeId value,
                                      SourceRange range)
{
    countEffects(effects, CauseKind::Property, name, range);
    // The other side can call what is in it, now or later.
    _shapes.forEachArrow(value, ArrowPosition::Given, [&](EffectNode node, ArrowPosition position) {
        if (position != ArrowPosition::Taken)
            count(node, CauseKind::Property, name, range);
    });
}

// }}}
// {{{ What ends a block

void EffectWalk::countFinishing(OwnedKind const* kind, std::string name, SourceRange range)
{
    auto const countBuiltin = [&](std::string_view function) {
        auto const* const known = _catalogue.findFunction(function);
        countEffects(known == nullptr ? _shapes.notKnown()
                                      : effectsAtArgument(known->type, known->effects, known->arity).own,
                     CauseKind::Finishes,
                     std::move(name),
                     range);
    };
    auto const countOwn = [&](KnownName const* function) {
        if (function == nullptr)
            countEffects(_shapes.notKnown(), CauseKind::Finishes, std::move(name), range);
        else
            count(_shapes[_shapes.instance(function->type, {}, kind->finishedBy, function->definition)].arrow,
                  CauseKind::Finishes,
                  std::move(name),
                  range);
    };
    if (kind == nullptr)
    {
        countOwn(nullptr);
    }
    else if (auto const* const builtin = std::get_if<BuiltinRef>(&kind->function))
    {
        countBuiltin(builtin->name);
    }
    else if (auto const* const import = std::get_if<ImportRef>(&kind->function))
    {
        countOwn(importedName(*import));
    }
    else if (auto const* const topLevel = std::get_if<TopLevelRef>(&kind->function))
    {
        // A function that stands in front of the closing one can end a value, too.
        auto const shared = _group.find(topLevel->binding);
        auto const& known = _topLevel[std::to_underlying(topLevel->binding)];
        if (shared != _group.end())
            count(_shapes[shared->second.shape].arrow, CauseKind::Finishes, std::move(name), range);
        else
            countOwn(known ? &*known : nullptr);
    }
}

OwnedKind const* EffectWalk::finisherOf(syntax::NodeId pattern)
{
    auto const* const type = typeAt(pattern);
    auto const* named = type == nullptr ? nullptr : std::get_if<typedtree::NamedType>(type);
    while (named != nullptr && named->module != BuiltinModule && _file.ownedKinds.find(*named) == nullptr)
    {
        // Such as `type Log = FileHandle where …`.
        auto const* const parts = _shapes.partsOf({ .module = named->module, .name = named->name });
        auto const* const conversion =
            parts == nullptr ? nullptr : std::get_if<ConversionParts>(&parts->definition);
        if (conversion == nullptr || !conversion->base)
            return {};
        auto const& base = *conversion->base;
        auto const& function = std::get<typedtree::FunctionType>(base.types[base.type]);
        named = std::get_if<typedtree::NamedType>(&base.types[function.result]);
    }
    return named == nullptr ? nullptr : _file.ownedKinds.find(*named);
}

void EffectWalk::finishLater(syntax::Pattern const& pattern)
{
    auto const* const name = std::get_if<syntax::NamePattern>(&pattern.node);
    // The types make sure that it has to be finished.
    countFinishing(finisherOf(pattern.id), name == nullptr ? std::string {} : name->name, pattern.range);
}

void EffectWalk::finishParameters(std::span<syntax::Parameter const> parameters)
{
    for (auto const& parameter: parameters)
        finishNames(*parameter.pattern);
}

void EffectWalk::finishNames(syntax::Pattern const& pattern)
{
    syntax::forEachName(pattern, [&](syntax::Pattern const& name) {
        if (_ownership.ends.names.contains(name.id))
            finishLater(name);
    });
}

void EffectWalk::finishValues(syntax::Pattern const& pattern, std::span<FinishedValue const> values)
{
    for (auto const& value: values)
    {
        // Alternatives name the same value at several places.
        auto const* first = &pattern;
        syntax::forEachName(pattern, [&](syntax::Pattern const& name) {
            auto const* const target = targetOf(name.id);
            auto const* const local = target == nullptr ? nullptr : std::get_if<LocalRef>(target);
            if (first == &pattern && local != nullptr && local->local == value.names.front())
                first = &name;
        });
        auto const* const name = std::get_if<syntax::NamePattern>(&first->node);
        countFinishing(value.kind, name == nullptr ? std::string {} : name->name, first->range);
    }
}

void EffectWalk::exportVariable(std::string name, SourceRange range)
{
    countEffects({ Effect::Env, Effect::State }, CauseKind::Export, std::move(name), range);
}

// }}}

} // namespace endo::frontend
