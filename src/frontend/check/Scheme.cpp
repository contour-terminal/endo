// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/EffectScheme.hpp>
#include <frontend/check/Scheme.hpp>
#include <frontend/check/Target.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

namespace
{
    using typedtree::TypeId;

    constexpr auto LimitNames = std::array<std::string_view, TypeLimitCount> {
        "comparable", "ordered", "functionFree", "integer", "number"
    };

    /// @return `'a` to `'z`, then `'a1` and so on.
    [[nodiscard]] std::string variableName(std::size_t index)
    {
        constexpr auto Letters = std::string_view { "abcdefghijklmnopqrstuvwxyz" };
        auto const round = index / Letters.size();
        auto const letter = Letters[index % Letters.size()];
        return round == 0 ? std::format("'{}", letter) : std::format("'{}{}", letter, round);
    }

    /// Writes types as Endo does.
    class TypeWriter
    {
      public:
        /// @param types Has the types.
        /// @param effects The effects of the type to write; null to leave them out. Must outlive this object.
        explicit TypeWriter(typedtree::TypeTable const& types, EffectScheme const* effects = nullptr):
            _types { types }, _effects { effects }
        {
        }

        /// Writes the type of a function or value.
        /// @param names The names of the parameters; empty if they are not to be written.
        [[nodiscard]] std::string definition(TypeId id, std::span<std::string const> names)
        {
            auto const* const type = std::get_if<typedtree::FunctionType>(&_types[id]);
            if (type == nullptr)
                return (*this)(id);
            auto const chain = chainOf(*type, Place::Parameter, names);
            auto const links = std::span { chain.links };
            // Without names, the last parameter is the one whose arrow does something. If none does, it makes
            // no difference which one it is.
            auto const acts = std::ranges::find_if(
                links, [](Link const& link) { return link.effects != LatentEffects {}; });
            auto const last = static_cast<std::size_t>(std::ranges::distance(links.begin(), acts)) + 1;
            auto const count = std::min(names.empty() ? last : names.size(), links.size());
            auto const rest = written(links.subspan(count), chain.result, Place::Inside);
            auto const own = links[count - 1].effects.own;
            return arrows(links.first(count), count == links.size() ? rest : std::format("({})", rest))
                   + (own.empty() ? std::string {} : std::format(" uses {}", typedtree::toString(own)));
        }

        [[nodiscard]] std::string operator()(TypeId id) { return std::visit(*this, _types[id]); }

        [[nodiscard]] std::string operator()(typedtree::PrimitiveType const& type) const
        {
            return std::string { primitiveInfo(type.primitive).name };
        }

        [[nodiscard]] std::string operator()(typedtree::TypeVariable const& type) const
        {
            return variableName(type.index);
        }

        [[nodiscard]] std::string operator()(typedtree::FunctionType const& type)
        {
            return function(type, Place::Inside);
        }

        [[nodiscard]] std::string operator()(typedtree::ListType const& type)
        {
            return generic("list", { type.element });
        }

        [[nodiscard]] std::string operator()(typedtree::OptionType const& type)
        {
            return generic("option", { type.value });
        }

        [[nodiscard]] std::string operator()(typedtree::ResultType const& type)
        {
            return generic("result", { type.ok, type.error });
        }

        [[nodiscard]] std::string operator()(typedtree::TupleType const& type)
        {
            return std::format("({})", joined(type.elements));
        }

        [[nodiscard]] std::string operator()(typedtree::RefType const& type)
        {
            return generic("ref", { type.value });
        }

        [[nodiscard]] std::string operator()(typedtree::LazyType const& type)
        {
            return generic("lazy", { type.value });
        }

        [[nodiscard]] std::string operator()(typedtree::SeqType const& type)
        {
            return generic("seq", { type.element });
        }

        [[nodiscard]] std::string operator()(typedtree::NamedType const& type)
        {
            auto const name = toString(TypeName { .module = type.module, .name = type.name });
            return type.arguments.empty() ? name : generic(name, type.arguments);
        }

      private:
        /// Where a function type stands. That decides what it means if it has no `uses`.
        enum class Place : uint8_t
        {
            Inside,    ///< In another type: it has no effects.
            Parameter, ///< It is the type of a parameter of the definition: it can have any effects.
        };

        /// A parameter of a function, and the arrow behind it.
        struct Link
        {
            std::string parameter; ///< The type of the parameter as text, with its name if that is wanted.
            LatentEffects effects; ///< What passing it does.
        };

        /// A function type with all its parameters.
        struct Chain
        {
            std::vector<Link> links; ///< The parameters, at least one.
            std::string result;      ///< The type behind the last arrow as text.
        };

        /// @return The entry of the next arrow. The arrows are written in the order of EffectScheme.
        [[nodiscard]] LatentEffects nextArrow()
        {
            auto const arrow = _next++;
            return _effects != nullptr && arrow < _effects->arrows.size() ? _effects->arrows[arrow]
                                                                          : LatentEffects {};
        }

        /// @param parameters Where function types stand that are parameters.
        [[nodiscard]] Chain chainOf(typedtree::FunctionType const& first,
                                    Place parameters,
                                    std::span<std::string const> names = {})
        {
            auto chain = Chain {};
            auto result = TypeId {};
            for (auto const* type = &first; type != nullptr;
                 type = std::get_if<typedtree::FunctionType>(&_types[result]))
            {
                auto effects = nextArrow();
                auto const* const taken = std::get_if<typedtree::FunctionType>(&_types[type->parameter]);
                auto text = taken == nullptr ? (*this)(type->parameter) : function(*taken, parameters);
                auto const index = chain.links.size();
                auto const word = markOf(type->passing);
                if (index < names.size() && !names[index].empty())
                    text = taken != nullptr && !word.empty()
                               ? std::format("({}: {}({}))", names[index], word, text)
                               : std::format("({}: {}{})", names[index], word, text);
                else
                    text = taken != nullptr ? std::format("{}({})", word, text)
                                            : std::format("{}{}", word, text);
                chain.links.push_back({ .parameter = std::move(text), .effects = std::move(effects) });
                result = type->result;
            }
            chain.result = (*this)(result);
            return chain;
        }

        [[nodiscard]] std::string function(typedtree::FunctionType const& type, Place place)
        {
            auto const chain = chainOf(type, Place::Inside);
            return written(chain.links, chain.result, place);
        }

        /// Writes a part of a chain that reaches to its end. Arrows with the same effects share a `uses`, and
        /// what is behind them stands in parentheses.
        [[nodiscard]] std::string written(std::span<Link const> links,
                                          std::string const& result,
                                          Place place) const
        {
            if (links.empty())
                return result;
            auto const& effects = links.front().effects;
            auto const other =
                std::ranges::find_if(links, [&](Link const& link) { return link.effects != effects; });
            auto const count = static_cast<std::size_t>(std::ranges::distance(links.begin(), other));
            // Without `uses`, a parameter would take any function.
            auto const needsUses =
                !effects.own.empty()
                || (_effects != nullptr && place == Place::Parameter && effects.ofParameters.empty());
            auto const rest = written(links.subspan(count), result, needsUses ? Place::Inside : place);
            return arrows(links.first(count), count == links.size() ? rest : std::format("({})", rest))
                   + (needsUses ? std::format(" uses {}", typedtree::toString(effects.own)) : std::string {});
        }

        /// @return `a -> b -> result`
        [[nodiscard]] static std::string arrows(std::span<Link const> links, std::string const& result)
        {
            auto text = std::string {};
            for (auto const& link: links)
                text += link.parameter + " -> ";
            return text + result;
        }

        [[nodiscard]] std::string generic(std::string_view name, std::vector<TypeId> const& arguments)
        {
            return std::format("{}<{}>", name, joined(arguments));
        }

        [[nodiscard]] std::string joined(std::vector<TypeId> const& types)
        {
            auto text = std::string {};
            for (auto const id: types)
            {
                // Messages leave them out. A declaration needs them, also since `uses` can have a comma.
                auto const needsParentheses =
                    _effects != nullptr && std::holds_alternative<typedtree::FunctionType>(_types[id]);
                auto const type = (*this)(id);
                text += text.empty() ? "" : ", ";
                text += needsParentheses ? std::format("({})", type) : type;
            }
            return text;
        }

        typedtree::TypeTable const& _types;
        EffectScheme const* _effects;
        std::size_t _next = 0; ///< The number of the next arrow.
    };

    /// @return The limits of the variables, as they stand behind a type; empty if there are none.
    [[nodiscard]] std::string limitsOf(Scheme const& scheme)
    {
        auto text = std::string {};
        auto separator = std::string_view { " with " };
        for (auto const index: std::views::iota(std::size_t { 0 }, scheme.variables.size()))
            for (auto const limit: scheme.variables[index])
                text += std::format(
                    "{}{}: {}", std::exchange(separator, ", "), variableName(index), toString(limit));
        return text;
    }

    /// The limit of a variable that cannot stand for a type that holds a ref, see EffectScheme::shown.
    constexpr auto RefFree = std::string_view { "refFree" };

    /// The limit of a variable whose values are kept, see EffectScheme::kept. It implies RefFree.
    constexpr auto Crosses = std::string_view { "crosses" };

    /// @param effects See EffectScheme::shown and EffectScheme::kept: if one is not known, all variables
    /// count.
    /// @return The limits as they stand behind a name, `<'a: ordered>`; empty if there are none.
    [[nodiscard]] std::string limitListOf(Scheme const& scheme, EffectScheme const& effects)
    {
        auto const counts = [](std::optional<std::vector<uint32_t>> const& variables, std::size_t index) {
            return !variables || std::ranges::contains(*variables, index);
        };
        auto list = std::string {};
        for (auto const index: std::views::iota(std::size_t { 0 }, scheme.variables.size()))
        {
            auto const& limits = scheme.variables[index];
            auto names = std::string {};
            auto const add = [&](std::string_view name) {
                names += std::format("{}{}", names.empty() ? "" : ", ", name);
            };
            for (auto const limit: limits)
                add(toString(limit));
            // What can be compared, and any number, holds no ref.
            auto const canHoldRef =
                std::ranges::all_of(limits, [](TypeLimit limit) { return limit == TypeLimit::FunctionFree; });
            if (canHoldRef && counts(effects.kept, index))
                add(Crosses);
            else if (canHoldRef && counts(effects.shown, index))
                add(RefFree);
            if (names.empty())
                continue;
            list += std::format("{}{}: {}",
                                list.empty() ? "" : ", ",
                                variableName(index),
                                names.contains(',') ? std::format("({})", names) : names);
        }
        return list.empty() ? list : std::format("<{}>", list);
    }
} // namespace

std::string_view toString(TypeLimit limit) noexcept
{
    return LimitNames.at(std::to_underlying(limit));
}

std::string_view markOf(typedtree::Passing passing) noexcept
{
    constexpr auto Marks = std::to_array<std::string_view>({ "", "mut ", "own " });
    return Marks[std::to_underlying(passing)];
}

std::string toString(TypeName const& name)
{
    // How the commands of a prompt are numbered is nothing that anybody has seen.
    auto const isOther =
        !name.module.empty() && name.module != BuiltinModule && !typedtree::isSessionName(name.module);
    return isOther ? std::format("{}.{}", name.module, name.name) : name.name;
}

std::string toString(Scheme const& scheme)
{
    return TypeWriter { scheme.types }.definition(scheme.type, {}) + limitsOf(scheme);
}

std::string toString(Scheme const& scheme,
                     EffectScheme const& effects,
                     std::span<std::string const> parameterNames)
{
    return TypeWriter { scheme.types, &effects }.definition(scheme.type, parameterNames) + limitsOf(scheme);
}

std::string declarationOf(std::string_view name,
                          Scheme const& scheme,
                          EffectScheme const& effects,
                          std::span<std::string const> parameterNames)
{
    auto writer = TypeWriter { scheme.types, &effects };
    auto const type =
        parameterNames.empty() ? writer(scheme.type) : writer.definition(scheme.type, parameterNames);
    return std::format("{}{} : {}", name, limitListOf(scheme, effects), type);
}

} // namespace endo::frontend
