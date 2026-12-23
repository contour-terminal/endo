// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/NumberText.hpp>
#include <frontend/check/PatternShape.hpp>
#include <frontend/check/Target.hpp>

namespace endo::frontend
{

namespace
{
    using typedtree::NumberClass;
    using typedtree::Primitive;

    /// The shapes of a list.
    constexpr auto EmptyList = std::string_view { "[]" };
    constexpr auto Cons = std::string_view { "::" };

    [[nodiscard]] std::span<UnionCase const> listCases()
    {
        static auto const cases =
            std::array { UnionCase { .name = std::string { EmptyList }, .content = CaseContent::Nothing },
                         UnionCase { .name = std::string { Cons }, .content = CaseContent::Value } };
        return cases;
    }

    [[nodiscard]] std::span<UnionCase const> boolCases()
    {
        static auto const cases =
            std::array { UnionCase { .name = "true", .content = CaseContent::Nothing },
                         UnionCase { .name = "false", .content = CaseContent::Nothing } };
        return cases;
    }

    /// @return The type that inference found for a pattern, or null.
    [[nodiscard]] typedtree::Type const* typeOf(syntax::Pattern const& pattern, TypedFile const& file)
    {
        auto const found = file.typeOf.find(pattern.id);
        return found == file.typeOf.end() ? nullptr : &file.types[found->second];
    }

    [[nodiscard]] Primitive const* primitiveIn(typedtree::Type const& type)
    {
        auto const* const primitive = std::get_if<typedtree::PrimitiveType>(&type);
        return primitive == nullptr ? nullptr : &primitive->primitive;
    }

    // {{{ Shapes

    [[nodiscard]] PatternShape shapeOfLiteral(syntax::Expr const& literal, typedtree::Type const* type)
    {
        auto shape = PatternShape { .family = ShapeFamily::Literal,
                                    .key = {},
                                    .prefix = {},
                                    .otherPrefix = {},
                                    .cases = {},
                                    .values = {},
                                    .parts = {} };
        if (auto const* const truth = std::get_if<syntax::BoolLit>(&literal.node))
        {
            shape.family = ShapeFamily::Cases;
            shape.key = truth->value ? "true" : "false";
            shape.cases = boolCases();
        }
        else if (std::holds_alternative<syntax::UnitLit>(literal.node))
        {
            shape.family = ShapeFamily::Single;
        }
        else if (auto const* const text = std::get_if<syntax::StringLit>(&literal.node))
        {
            shape.key = text->value;
        }
        else if (auto const* const number = std::get_if<syntax::NumberLit>(&literal.node))
        {
            auto const* const primitive = type == nullptr ? nullptr : primitiveIn(*type);
            if (number->unit)
                shape.key = valueKey(number->text, *number->unit);
            else
                shape.key = primitive == nullptr ? number->text : valueKey(number->text, *primitive);
            constexpr auto SmallBits = 16;
            if (primitive != nullptr && primitiveInfo(*primitive).numberClass != NumberClass::Float
                && primitiveInfo(*primitive).bits > 0 && primitiveInfo(*primitive).bits <= SmallBits)
                shape.values = std::size_t { 1 } << primitiveInfo(*primitive).bits;
        }
        return shape;
    }

    /// Finds the shape of a pattern by its kind.
    struct ShapeFinder
    {
        PatternCell cell;
        TypedFile const& file;
        UnionCases const& unions;

        std::optional<PatternShape> operator()(syntax::LiteralPattern const& node) const
        {
            return shapeOfLiteral(*node.literal, typeOf(*cell.pattern, file));
        }

        std::optional<PatternShape> operator()(syntax::TuplePattern const& node) const
        {
            auto parts = std::vector<ShapePart> {};
            for (auto const& element: node.elements)
                parts.push_back({ .name = {}, .cell = { .pattern = element.get(), .element = 0 } });
            return single(std::move(parts));
        }

        std::optional<PatternShape> operator()(syntax::RecordPattern const& node) const
        {
            auto parts = std::vector<ShapePart> {};
            for (auto const& field: node.fields)
                parts.push_back(
                    { .name = field.name, .cell = { .pattern = field.pattern.get(), .element = 0 } });
            return single(std::move(parts));
        }

        std::optional<PatternShape> operator()(syntax::ConstructorPattern const& node) const
        {
            auto const target = file.resolved.targets.find(cell.pattern->id);
            if (target == file.resolved.targets.end())
                return std::nullopt;
            auto const* const ref = std::get_if<CaseRef>(&target->second);
            if (ref == nullptr)
                return std::nullopt;
            auto parts = std::vector<ShapePart> {};
            if (node.argument)
                parts.push_back({ .name = {}, .cell = { .pattern = node.argument.get(), .element = 0 } });
            auto const prefix = std::string { node.name.substr(0, node.name.rfind('.') + 1) };
            // A case that is written without its module can be opened on its own, without the others.
            auto const otherPrefix = prefix.empty() ? std::string { unions.pathOf(ref->type) } : prefix;
            return PatternShape { .family = ShapeFamily::Cases,
                                  .key = ref->name,
                                  .prefix = prefix,
                                  .otherPrefix = otherPrefix,
                                  .cases = unions.find(ref->type),
                                  .values = {},
                                  .parts = std::move(parts) };
        }

        std::optional<PatternShape> operator()(syntax::ListPattern const& node) const
        {
            if (cell.element == node.elements.size())
                return list(EmptyList, {});
            return list(Cons,
                        { { .pattern = node.elements[cell.element].get(), .element = 0 },
                          { .pattern = cell.pattern, .element = cell.element + 1 } });
        }

        std::optional<PatternShape> operator()(syntax::ConsPattern const& node) const
        {
            return list(Cons,
                        { { .pattern = node.head.get(), .element = 0 },
                          { .pattern = node.tail.get(), .element = 0 } });
        }

        /// Names and `_` fit everything. The others do not get here.
        template <typename Node>
        std::optional<PatternShape> operator()(Node const& /*node*/) const
        {
            return std::nullopt;
        }

        [[nodiscard]] static PatternShape single(std::vector<ShapePart> parts)
        {
            return { .family = ShapeFamily::Single,
                     .key = {},
                     .prefix = {},
                     .otherPrefix = {},
                     .cases = {},
                     .values = {},
                     .parts = std::move(parts) };
        }

        [[nodiscard]] static PatternShape list(std::string_view key, std::vector<PatternCell> const& cells)
        {
            auto parts = std::vector<ShapePart> {};
            for (auto const& each: cells)
                parts.push_back({ .name = {}, .cell = each });
            return { .family = ShapeFamily::Cases,
                     .key = std::string { key },
                     .prefix = {},
                     .otherPrefix = {},
                     .cases = listCases(),
                     .values = {},
                     .parts = std::move(parts) };
        }
    };

    // }}}
    // {{{ Whether a pattern fits its type

    /// The built-in unions, whose types are no NamedType.
    [[nodiscard]] bool isTypeOfUnion(typedtree::Type const& type, TypeRef const& ref)
    {
        if (auto const* const named = std::get_if<typedtree::NamedType>(&type))
            return named->module == ref.module && named->name == ref.name;
        if (ref.module != BuiltinModule)
            return false;
        return ref.name == "option" ? std::holds_alternative<typedtree::OptionType>(type)
                                    : std::holds_alternative<typedtree::ResultType>(type);
    }

    /// Checks one pattern without what is inside.
    struct StateFinder
    {
        syntax::Pattern const& pattern;
        typedtree::Type const& type;
        TypedFile const& file;
        UnionCases const& unions;

        [[nodiscard]] static PatternState soundIf(bool isSound)
        {
            return isSound ? PatternState::Sound : PatternState::HasError;
        }

        PatternState operator()(syntax::LiteralPattern const& node) const
        {
            auto const* const primitive = primitiveIn(type);
            auto const& literal = node.literal->node;
            if (auto const* const number = std::get_if<syntax::NumberLit>(&literal))
            {
                if (number->unit)
                    return soundIf(std::holds_alternative<typedtree::NamedType>(type));
                if (primitive == nullptr)
                    return PatternState::HasError;
                auto const kind = primitiveInfo(*primitive).numberClass;
                return soundIf(kind != NumberClass::None && fits(number->text, *primitive)
                               && (kind == NumberClass::Float || formOf(number->text) == NumberForm::Whole));
            }
            if (primitive == nullptr)
                return PatternState::HasError;
            if (std::holds_alternative<syntax::StringLit>(literal))
                return soundIf(*primitive == Primitive::Str);
            if (std::holds_alternative<syntax::BoolLit>(literal))
                return soundIf(*primitive == Primitive::Bool);
            return soundIf(*primitive == Primitive::Unit);
        }

        PatternState operator()(syntax::TuplePattern const& node) const
        {
            auto const* const tuple = std::get_if<typedtree::TupleType>(&type);
            return soundIf(tuple != nullptr && tuple->elements.size() == node.elements.size());
        }

        PatternState operator()(syntax::RecordPattern const& /*node*/) const
        {
            return soundIf(std::holds_alternative<typedtree::NamedType>(type));
        }

        PatternState operator()(syntax::ListPattern const& /*node*/) const
        {
            return soundIf(std::holds_alternative<typedtree::ListType>(type));
        }

        PatternState operator()(syntax::ConsPattern const& /*node*/) const
        {
            return soundIf(std::holds_alternative<typedtree::ListType>(type));
        }

        PatternState operator()(syntax::ConstructorPattern const& node) const
        {
            auto const target = file.resolved.targets.find(pattern.id);
            auto const* const ref =
                target == file.resolved.targets.end() ? nullptr : std::get_if<CaseRef>(&target->second);
            if (ref == nullptr || !isTypeOfUnion(type, ref->type))
                return PatternState::HasError;
            auto const cases = unions.find(ref->type);
            auto const known = std::ranges::find(cases, ref->name, &UnionCase::name);
            return soundIf(known != cases.end()
                           && (known->content == CaseContent::Value) == (node.argument != nullptr));
        }

        PatternState operator()(syntax::ErrorPattern const& /*node*/) const { return PatternState::HasError; }

        template <typename Node>
        PatternState operator()(Node const& /*node*/) const
        {
            return PatternState::Sound;
        }
    };

    // }}}
} // namespace

PatternCell withoutNames(PatternCell cell)
{
    while (auto const* const named = std::get_if<syntax::AsPattern>(&cell.pattern->node))
        cell.pattern = named->pattern.get();
    return cell;
}

bool isWildcard(PatternCell cell)
{
    auto const& node = withoutNames(cell).pattern->node;
    return std::holds_alternative<syntax::WildcardPattern>(node)
           || std::holds_alternative<syntax::NamePattern>(node);
}

std::optional<PatternShape> shapeOf(PatternCell cell, TypedFile const& file, UnionCases const& unions)
{
    cell = withoutNames(cell);
    return std::visit(ShapeFinder { .cell = cell, .file = file, .unions = unions }, cell.pattern->node);
}

PatternState stateOf(syntax::Pattern const& pattern, TypedFile const& file, UnionCases const& unions)
{
    auto const* const type = typeOf(pattern, file);
    if (type == nullptr)
        return PatternState::HasError;
    auto state = std::visit(StateFinder { .pattern = pattern, .type = *type, .file = file, .unions = unions },
                            pattern.node);
    syntax::forEachChild(pattern, [&](auto const& child) {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Pattern>)
            if (state == PatternState::Sound)
                state = stateOf(child, file, unions);
    });
    return state;
}

} // namespace endo::frontend
