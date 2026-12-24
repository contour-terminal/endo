// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <format>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>
#include <variant>

#include <frontend/SourcePosition.hpp>
#include <frontend/Utf8.hpp>
#include <frontend/check/EffectFixes.hpp>
#include <frontend/check/EffectScheme.hpp>

namespace endo::frontend
{

namespace
{
    using typedtree::EffectSet;

    /// How far `uses` and `=` stand to the right of the line that they belong to.
    constexpr auto UsesIndent = std::size_t { 4 };
    constexpr auto EqualsIndent = std::size_t { 2 };

    /// @return The range between two places.
    [[nodiscard]] SourceRange between(SourcePosition const& from, SourcePosition const& to)
    {
        return { .line = from.line, .column = from.column, .endLine = to.line, .endColumn = to.column };
    }

    [[nodiscard]] std::string usesOf(EffectSet effects)
    {
        return std::format("uses {}", toString(typedtree::shortest(effects)));
    }

    /// @return Whether a comment is one that programs read, such as `# expect: 1`: a word without capital
    ///         letters and then a colon.
    [[nodiscard]] bool isDirective(syntax::Comment const& comment)
    {
        auto text = std::string_view { comment.text };
        if (!text.starts_with("# "))
            return false;
        text.remove_prefix(2);
        auto const word = text.substr(0, text.find(':'));
        return word.size() < text.size() && !word.empty()
               && std::ranges::all_of(
                   word, [](char each) { return (each >= 'a' && each <= 'z') || each == '-'; });
    }

    /// @return The line in front of which the `uses` of a file belongs.
    [[nodiscard]] uint32_t lineForUses(syntax::File const& file)
    {
        auto line = file.statements.front()->range.line;
        for (auto const& comment: file.comments | std::views::reverse)
        {
            if (comment.range.endLine >= line)
                continue;
            auto const isInterpreter = comment.range.line == 1 && comment.text.starts_with("#!");
            if (comment.range.endLine + 1 != line || isInterpreter || isDirective(comment))
                break;
            line = comment.range.line;
        }
        return line;
    }

    [[nodiscard]] std::optional<std::string> textOf(syntax::TypeExpr const& type);

    /// @return Types with a text in between; nothing if one of them has no text.
    [[nodiscard]] std::optional<std::string> joined(std::vector<syntax::TypePtr> const& types)
    {
        auto all = std::string {};
        for (auto const& type: types)
        {
            auto const text = textOf(*type);
            if (!text)
                return std::nullopt;
            auto const isFunction = std::holds_alternative<syntax::FunctionType>(type->node);
            all += std::format("{}{}", all.empty() ? "" : ", ", isFunction ? "(" + *text + ")" : *text);
        }
        return all;
    }

    /// @return A type as it is written; nothing if a value or a condition is in it.
    std::optional<std::string> textOf(syntax::TypeExpr const& type)
    {
        if (auto const* const named = std::get_if<syntax::NamedType>(&type.node))
        {
            if (named->arguments.empty())
                return named->name;
            return joined(named->arguments).transform([&](std::string const& arguments) {
                return std::format("{}<{}>", named->name, arguments);
            });
        }
        if (auto const* const variable = std::get_if<syntax::TickType>(&type.node))
            return "'" + variable->name;
        if (std::holds_alternative<syntax::UnitType>(type.node))
            return "()";
        if (auto const* const tuple = std::get_if<syntax::TupleType>(&type.node))
            return joined(tuple->elements).transform([](std::string const& elements) {
                return std::format("({})", elements);
            });
        if (auto const* const function = std::get_if<syntax::FunctionType>(&type.node))
        {
            auto const effects = function->uses ? effectsIn(*function->uses) : EffectSet {};
            return frontend::textOf(*function, effects);
        }
        return std::nullopt;
    }
} // namespace

std::optional<std::string> textOf(syntax::FunctionType const& type, EffectSet effects)
{
    auto const part = [](syntax::TypeExpr const& each) {
        auto const isFunction = std::holds_alternative<syntax::FunctionType>(each.node);
        return textOf(each).transform(
            [&](std::string const& text) { return isFunction ? std::format("({})", text) : text; });
    };
    auto all = std::string {};
    for (auto const& parameter: type.parameters)
    {
        auto const text = part(*parameter.type);
        if (!text)
            return std::nullopt;
        all += parameter.name.empty() ? std::format("{} -> ", *text)
                                      : std::format("({}: {}) -> ", parameter.name, *text);
    }
    return part(*type.result).transform([&](std::string const& result) {
        return effects.empty() ? all + result : std::format("{}{} {}", all, result, usesOf(effects));
    });
}

TextEdit insertedBefore(SourceRange const& range, std::string text)
{
    return { .range = between(startOf(range), startOf(range)), .text = std::move(text) };
}

TextEdit insertedBehind(SourceRange const& range, std::string text)
{
    return { .range = between(endOf(range), endOf(range)), .text = std::move(text) };
}

CorrectedUses correctedList(syntax::EffectList const& written, EffectSet needed, IdleEffects idle)
{
    auto const useful = typedtree::withImplied(needed);
    auto const isKept = [&](syntax::Effect const& each) {
        auto const effect = typedtree::effectNamed(each.name);
        return effect && (idle == IdleEffects::Kept || useful.contains(*effect));
    };
    auto names = std::string {};
    auto kept = EffectSet {};
    auto fix = std::vector<TextEdit> {};
    auto const* previous = static_cast<syntax::Effect const*>(nullptr);
    for (auto const& each: written.effects)
    {
        if (isKept(each))
        {
            names += std::format("{}{}", names.empty() ? "" : ", ", each.name);
            // The first one that stays moves to where the first one stood.
            if (kept.empty() && previous != nullptr)
                fix = { { .range = between(startOf(written.effects.front().range), startOf(each.range)),
                          .text = {} } };
            kept = kept | EffectSet { *typedtree::effectNamed(each.name) };
        }
        else if (!kept.empty())
            fix.push_back({ .range = between(endOf(previous->range), endOf(each.range)), .text = {} });
        previous = &each;
    }
    auto const added = typedtree::shortest(needed - typedtree::withImplied(kept));
    if (kept.empty())
    {
        auto text = usesOf(added);
        auto const isRight = written.effects.empty() && added.empty();
        fix = isRight ? std::vector<TextEdit> {}
                      : std::vector { TextEdit { .range = written.range, .text = text } };
        return { .text = std::move(text), .fix = std::move(fix) };
    }
    if (!added.empty())
    {
        auto const text = std::format(", {}", toString(added));
        names += text;
        fix.push_back(insertedBehind(written.effects.back().range, text));
    }
    return { .text = std::format("uses {}", names), .fix = std::move(fix) };
}

CorrectedUses correctedFunction(EffectDefinition const& function,
                                EffectSet needed,
                                IdleEffects idle,
                                std::span<syntax::Comment const> comments)
{
    auto const& binding = *function.binding;
    if (binding.clauses.uses)
        return correctedList(*binding.clauses.uses, needed, idle);

    auto text = usesOf(needed);
    if (needed.empty())
        return { .text = std::move(text), .fix = {} };
    auto const indent = std::size_t { function.column } - 1;
    auto const line = std::format("\n{}{}", std::string(indent + UsesIndent, ' '), text);
    auto const gap = between(endOf(binding.head), startOf(binding.equals));
    auto const isOneLine = binding.body->range.endLine == binding.equals.line;
    auto const hasComment = std::ranges::any_of(comments, [&](syntax::Comment const& comment) {
        return startOf(gap) <= startOf(comment.range) && startOf(comment.range) < endOf(gap);
    });
    auto const movesEquals =
        !isOneLine && gap.line == gap.endLine && binding.clauses.conditions.empty() && !hasComment;
    auto edit =
        movesEquals
            ? TextEdit { .range = gap,
                         .text = std::format("{}\n{}", line, std::string(indent + EqualsIndent, ' ')) }
            : insertedBehind(binding.head, line);
    return { .text = std::move(text), .fix = { std::move(edit) } };
}

CorrectedUses correctedFile(syntax::File const& file, EffectSet needed)
{
    if (file.uses)
        return correctedList(*file.uses, needed, IdleEffects::Removed);
    auto text = usesOf(needed);
    if (needed.empty() || file.statements.empty())
        return { .text = std::move(text), .fix = {} };
    auto const start = SourcePosition { .line = lineForUses(file), .column = 1 };
    auto edit = TextEdit { .range = between(start, start), .text = text + "\n\n" };
    return { .text = std::move(text), .fix = { std::move(edit) } };
}

std::vector<TextEdit> correctedType(WrittenFunctionType const& type,
                                    SourceRange const& range,
                                    EffectSet needed)
{
    if (type.type->uses)
        return correctedList(*type.type->uses, needed, IdleEffects::Kept).fix;
    auto const text = " " + usesOf(needed);
    if (!type.isResult || type.type->parentheses == syntax::Parentheses::Around)
        return { insertedBehind(range, text) };
    return { insertedBefore(range, "("), insertedBehind(range, text + ")") };
}

} // namespace endo::frontend
