// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <cstddef>
#include <format>
#include <iterator>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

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
        explicit TypeWriter(typedtree::TypeTable const& types): _types { types } {}

        [[nodiscard]] std::string operator()(TypeId id) const { return std::visit(*this, _types[id]); }

        [[nodiscard]] std::string operator()(typedtree::PrimitiveType const& type) const
        {
            return std::string { primitiveInfo(type.primitive).name };
        }

        [[nodiscard]] std::string operator()(typedtree::TypeVariable const& type) const
        {
            return variableName(type.index);
        }

        [[nodiscard]] std::string operator()(typedtree::FunctionType const& type) const
        {
            auto const isFunction = std::holds_alternative<typedtree::FunctionType>(_types[type.parameter]);
            auto const parameter = (*this)(type.parameter);
            return std::format(
                "{} -> {}", isFunction ? std::format("({})", parameter) : parameter, (*this)(type.result));
        }

        [[nodiscard]] std::string operator()(typedtree::ListType const& type) const
        {
            return generic("list", { type.element });
        }

        [[nodiscard]] std::string operator()(typedtree::OptionType const& type) const
        {
            return generic("option", { type.value });
        }

        [[nodiscard]] std::string operator()(typedtree::ResultType const& type) const
        {
            return generic("result", { type.ok, type.error });
        }

        [[nodiscard]] std::string operator()(typedtree::TupleType const& type) const
        {
            return std::format("({})", joined(type.elements));
        }

        [[nodiscard]] std::string operator()(typedtree::RefType const& type) const
        {
            return generic("ref", { type.value });
        }

        [[nodiscard]] std::string operator()(typedtree::LazyType const& type) const
        {
            return generic("lazy", { type.value });
        }

        [[nodiscard]] std::string operator()(typedtree::SeqType const& type) const
        {
            return generic("seq", { type.element });
        }

        [[nodiscard]] std::string operator()(typedtree::NamedType const& type) const
        {
            auto const name = toString(TypeName { .module = type.module, .name = type.name });
            return type.arguments.empty() ? name : generic(name, type.arguments);
        }

      private:
        [[nodiscard]] std::string generic(std::string_view name, std::vector<TypeId> const& arguments) const
        {
            return std::format("{}<{}>", name, joined(arguments));
        }

        [[nodiscard]] std::string joined(std::vector<TypeId> const& types) const
        {
            auto text = std::string {};
            for (auto const id: types)
                text += std::format("{}{}", text.empty() ? "" : ", ", (*this)(id));
            return text;
        }

        typedtree::TypeTable const& _types;
    };
} // namespace

std::string_view toString(TypeLimit limit) noexcept
{
    return LimitNames.at(std::to_underlying(limit));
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
    auto text = TypeWriter { scheme.types }(scheme.type);
    auto separator = std::string_view { " with " };
    for (auto const index: std::views::iota(std::size_t { 0 }, scheme.variables.size()))
        for (auto const limit: scheme.variables[index])
            text +=
                std::format("{}{}: {}", std::exchange(separator, ", "), variableName(index), toString(limit));
    return text;
}

} // namespace endo::frontend
