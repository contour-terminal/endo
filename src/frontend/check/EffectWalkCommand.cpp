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
#include <frontend/check/KeptValues.hpp>
#include <frontend/syntax/Table.hpp>

/// Commands, properties, and what ends a block.
namespace endo::frontend
{

namespace
{
    using typedtree::Effect;
    using typedtree::EffectSet;

    /// What code of which nothing is known can do.
    constexpr auto Anything = EffectSet { Effect::Process, Effect::State };

    /// What reading or setting a property of the shell does. The lowering makes calls of `Prompt.get`,
    /// `Prompt.set` and `Prompt.setFunction` of it, whose effects these are.
    constexpr auto OfShellProperties = EffectSet { Effect::State };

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
    });

    /// A built-in command that reads its input, which is the terminal if nothing else is given. Those that
    /// have the effect `console` anyway are not listed.
    struct InputRow
    {
        std::string_view command; ///< The command.
        /// How many words at the end have to be there and to be no options, so that it reads files instead;
        /// nothing if it always reads its input.
        std::optional<std::size_t> words;
    };

    constexpr auto InputRows = std::to_array<InputRow>({
        { .command = "cat", .words = 1 },
        { .command = "cut", .words = 1 },
        { .command = "grep", .words = 2 }, // The first one is what it looks for.
        { .command = "head", .words = 1 },
        { .command = "sort", .words = 1 },
        { .command = "tail", .words = 1 },
        { .command = "tee", .words = {} },
        { .command = "tr", .words = {} },
        { .command = "uniq", .words = 1 },
        { .command = "wc", .words = 1 },
    });

    // }}}
    // {{{ Words

    /// What a word can be to a command.
    enum class WordRole : uint8_t
    {
        Anything, ///< An option, or a `-`, which stands for the input; or it is not known, and maybe no word.
        Option,   ///< An option. The word behind it can belong to it.
        Name,     ///< Something else, such as the name of a file.
    };

    [[nodiscard]] WordRole roleOf(ExpandedWord const& word, ExpandedWords const& all)
    {
        if (word.fragments.empty())
            return WordRole::Name;
        if (auto const* const computed = std::get_if<std::size_t>(&word.fragments.front()))
            // A home directory is a path from the root.
            return std::holds_alternative<HomeOf>(all.computed.at(*computed)) ? WordRole::Name
                                                                              : WordRole::Anything;
        // A pattern gives at least one name, or the command does not run.
        auto const& text = std::get<std::string>(word.fragments.front());
        if (!text.starts_with('-'))
            return WordRole::Name;
        return text == "-" ? WordRole::Anything : WordRole::Option;
    }

    [[nodiscard]] std::vector<WordRole> rolesOf(std::span<syntax::CommandArgument const> arguments)
    {
        auto roles = std::vector<WordRole> {};
        for (auto const& argument: arguments)
        {
            auto const words = argument.kind == syntax::ArgumentKind::Word
                                   ? expandWord(argument).transform([](ExpandedWords const& all) {
                                         return all.words
                                                | std::views::transform([&](ExpandedWord const& each) {
                                                      return roleOf(each, all);
                                                  })
                                                | std::ranges::to<std::vector>();
                                     })
                                   : std::vector { WordRole::Anything };
            // One with an error can be anything.
            roles.append_range(words.value_or(std::vector { WordRole::Anything }));
        }
        return roles;
    }

    /// @param stage The first stage of a command, a built-in one.
    /// @return Whether it can read the terminal. In doubt it does.
    [[nodiscard]] bool canReadTerminal(syntax::ProgramStage const& stage, BuiltinCommand const& command)
    {
        auto const* const row = syntax::findRow(InputRows, command.name, &InputRow::command);
        if (row == nullptr
            || std::ranges::contains(stage.redirects, syntax::RedirectKind::Input, &syntax::Redirect::kind))
            return false;
        auto const roles = rolesOf(stage.arguments);
        if (!row->words || roles.size() < *row->words || std::ranges::contains(roles, WordRole::Anything))
            return true;
        // The first of the words at the end can belong to an option in front of it.
        auto const end = std::span { roles }.last(std::min(roles.size(), *row->words + 1));
        return std::ranges::contains(end, WordRole::Option);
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
        auto const place = &stage == &node.stages.front() ? StagePlace::First : StagePlace::Later;
        ofPrograms = ofPrograms | walkProgram(std::get<syntax::ProgramStage>(stage), place);
    }
    // An external program can print anyway.
    auto const known = _file.commands.find(expr.id);
    auto const isCaptured = known != _file.commands.end() && known->second == CommandPlace::Value;
    if (!isCaptured && !ofPrograms.contains(Effect::Process))
        countEffects({ Effect::Console }, CauseKind::Prints, {}, expr.range);
    return { .shape = _shapes.make(ShapeKind::Result, { last, PlainShape }) };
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
    auto const get = useKnown(node, *known, name).shape;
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
        writeForeignProperty(name, Anything, value.first, property.range);
        return;
    }
    auto const set = useKnown(property.id, *known, name).shape;
    count(_shapes[set].arrow, CauseKind::Property, name, property.range);
    _shapes.flow(value.first, _shapes.part(set, 0), value.second);
}

EffectWalk::Value EffectWalk::readShellProperty(syntax::NodeId node, std::string name, SourceRange range)
{
    // No property that can be read holds a function.
    countEffects(OfShellProperties, CauseKind::Property, std::move(name), range);
    return { .shape = _shapes.fresh(typeOf(node)) };
}

void EffectWalk::writeShellProperty(std::string const& name, ShapeId value, SourceRange range)
{
    writeForeignProperty(name, OfShellProperties, value, range);
}

EffectWalk::Value EffectWalk::readImportedProperty(syntax::NodeId node,
                                                   ImportRef const& import,
                                                   SourceRange range)
{
    auto const* const known = importedName(import);
    auto const* const value = valueOf(import);
    if (known == nullptr || value == nullptr || !value->effects)
        return readUnknownProperty(node, import.name, range);
    countEffects(value->effects->get.own, CauseKind::Property, import.name, range);
    return useKnown(node, *known, import.name);
}

EffectWalk::Value EffectWalk::readUnknownProperty(syntax::NodeId node, std::string name, SourceRange range)
{
    countEffects(Anything, CauseKind::Property, std::move(name), range);
    auto const shape = _shapes.fresh(typeOf(node));
    _shapes.forEachArrow(shape, ArrowPosition::Given, [&](EffectNode arrow, ArrowPosition /*position*/) {
        _graph.add(arrow, Anything);
    });
    return { .shape = shape };
}

void EffectWalk::writeImportedProperty(ImportRef const& import, ShapeId value, SourceRange range)
{
    auto const* const known = valueOf(import);
    auto const effects = known == nullptr || !known->effects ? Anything : known->effects->set.own;
    writeForeignProperty(import.name, effects, value, range);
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

std::optional<EffectSet> EffectWalk::effectsOfFinishing(syntax::NodeId pattern) const
{
    auto const* const type = typeAt(pattern);
    auto const* named = type == nullptr ? nullptr : std::get_if<typedtree::NamedType>(type);
    while (named != nullptr && named->module != BuiltinModule)
    {
        // Such as `type Log = FileHandle where …`.
        auto const* const parts = _shapes.partsOf({ .module = named->module, .name = named->name });
        auto const* const conversion =
            parts == nullptr ? nullptr : std::get_if<ConversionParts>(&parts->definition);
        if (conversion == nullptr || !conversion->base)
            return std::nullopt;
        auto const& base = *conversion->base;
        auto const& function = std::get<typedtree::FunctionType>(base.types[base.type]);
        named = std::get_if<typedtree::NamedType>(&base.types[function.result]);
    }
    auto const* const known = named == nullptr ? nullptr : _catalogue.findType(named->name);
    auto const* const finish = known == nullptr ? nullptr : _catalogue.findFunction(known->closedBy);
    return finish == nullptr
               ? std::nullopt
               : std::optional { effectsAtArgument(finish->type, finish->effects, finish->arity).own };
}

void EffectWalk::finishLater(syntax::Pattern const& pattern)
{
    auto const* const name = std::get_if<syntax::NamePattern>(&pattern.node);
    countEffects(effectsOfFinishing(pattern.id).value_or(Anything),
                 CauseKind::Finishes,
                 name == nullptr ? std::string {} : name->name,
                 pattern.range);
}

void EffectWalk::finishNewValues(syntax::Pattern const& pattern, syntax::Expr const& subject)
{
    auto const isRead = [&](Target const& target) {
        auto const* const own = std::get_if<TopLevelRef>(&target);
        auto const* const import = std::get_if<ImportRef>(&target);
        return (own != nullptr
                && _file.resolved.bindings[std::to_underlying(own->binding)].kind == BindingKind::Getter)
               || (import != nullptr && isProperty(*import));
    };
    if (auto const* const paren = std::get_if<syntax::Paren>(&subject.node))
    {
        finishNewValues(pattern, *paren->inner);
        return;
    }
    // `match (a, b) with` only looks at both.
    auto const* const parts = std::get_if<syntax::TuplePattern>(&pattern.node);
    auto const* const values = std::get_if<syntax::Tuple>(&subject.node);
    if (parts != nullptr && values != nullptr)
    {
        for (auto const& [part, value]: std::views::zip(parts->elements, values->elements))
            finishNewValues(*part, *value);
        return;
    }
    if (isKept(_file, subject, isRead))
        return;
    auto todo = std::vector { &pattern };
    while (!todo.empty())
    {
        auto const& next = *todo.back();
        todo.pop_back();
        if (auto const* const name = std::get_if<syntax::NamePattern>(&next.node))
            if (auto const effects = effectsOfFinishing(next.id))
                countEffects(*effects, CauseKind::Finishes, name->name, next.range);
        syntax::forEachChild(next, [&](auto const& child) {
            if constexpr (std::same_as<std::remove_cvref_t<decltype(child)>, syntax::Pattern>)
                todo.push_back(&child);
        });
    }
}

void EffectWalk::exportVariable(syntax::Pattern const& pattern)
{
    auto const* const name = std::get_if<syntax::NamePattern>(&pattern.node);
    countEffects(
        { Effect::Env }, CauseKind::Export, name == nullptr ? std::string {} : name->name, pattern.range);
}

// }}}

} // namespace endo::frontend
