// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/check/BuiltinSchemes.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend
{

namespace
{
    /// Makes a type from the variables of its scheme.
    using MakeType = TermId (*)(Unifier&, std::span<TermId const>);

    /// The type of a name that is a part of the language.
    struct LanguageScheme
    {
        std::string_view name;        ///< The name.
        std::size_t variables;        ///< The number of its type variables.
        LimitSet limits;              ///< The limits of each variable.
        typedtree::EffectSet effects; ///< What its use, or its call, does.
        MakeType make;                ///< Makes the type.
    };

    constexpr auto LanguageValues = std::to_array<LanguageScheme>({
        { .name = "args",
          .variables = 0,
          .limits = {},
          .effects = {},
          .make =
              [](Unifier& unifier, std::span<TermId const>) {
                  return unifier.make(TermKind::List, { unifier.primitive(typedtree::Primitive::Str) });
              } },
        { .name = "force",
          .variables = 1,
          .limits = {},
          .effects = {},
          .make =
              [](Unifier& unifier, std::span<TermId const> of) {
                  return unifier.function(unifier.make(TermKind::Lazy, { of[0] }), of[0]);
              } },
        { .name = "ref",
          .variables = 1,
          .limits = { TypeLimit::FunctionFree },
          .effects = { typedtree::Effect::State },
          .make =
              [](Unifier& unifier, std::span<TermId const> of) {
                  return unifier.function(of[0], unifier.make(TermKind::Ref, { of[0] }));
              } },
    });

    constexpr auto LanguageCases = std::to_array<LanguageScheme>({
        { .name = "Some",
          .variables = 1,
          .limits = {},
          .effects = {},
          .make =
              [](Unifier& unifier, std::span<TermId const> of) {
                  return unifier.function(of[0], unifier.make(TermKind::Option, { of[0] }));
              } },
        { .name = "None",
          .variables = 1,
          .limits = {},
          .effects = {},
          .make = [](Unifier& unifier,
                     std::span<TermId const> of) { return unifier.make(TermKind::Option, { of[0] }); } },
        { .name = "Ok",
          .variables = 2,
          .limits = {},
          .effects = {},
          .make =
              [](Unifier& unifier, std::span<TermId const> of) {
                  return unifier.function(of[0], unifier.make(TermKind::Result, { of[0], of[1] }));
              } },
        { .name = "Error",
          .variables = 2,
          .limits = {},
          .effects = {},
          .make =
              [](Unifier& unifier, std::span<TermId const> of) {
                  return unifier.function(of[1], unifier.make(TermKind::Result, { of[0], of[1] }));
              } },
    });

    /// The records of the catalogue whose values can be compared with `<`.
    constexpr auto OrderedTypes = std::to_array<std::string_view>({ "DateTime", "Size", "TimeSpan" });

    [[nodiscard]] InferredScheme schemeOf(LanguageScheme const& row, Unifier& unifier)
    {
        auto variables = std::vector<TermId> {};
        for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, row.variables))
            variables.push_back(unifier.variable(Unifier::GenericLevel, 0, row.limits));
        auto const type = row.make(unifier, variables);
        // The order of the first use can be another one, as for `Error`.
        return unifier.generalise(type, Unifier::GenericLevel);
    }
} // namespace

bool builtinTypeMeets(Catalogue const& catalogue, TypeName const& type, TypeLimit limit)
{
    if (limit == TypeLimit::Ordered)
        return std::ranges::contains(OrderedTypes, type.name);
    if (limit == TypeLimit::FunctionFree)
        return true; // No type of the catalogue holds a function.
    auto const* const known = catalogue.findType(type.name);
    return known != nullptr && known->declaration != nullptr;
}

std::optional<typedtree::EffectSet> effectsOfLanguageName(std::string_view name)
{
    auto const* const value = syntax::findRow(LanguageValues, name, &LanguageScheme::name);
    auto const* const row =
        value != nullptr ? value : syntax::findRow(LanguageCases, name, &LanguageScheme::name);
    return row == nullptr ? std::nullopt : std::optional { row->effects };
}

bool makesText(std::string_view name)
{
    constexpr auto Functions =
        std::to_array<std::string_view>({ "Prompt.show", "print", "println", "toText" });
    return std::ranges::contains(Functions, name);
}

bool changesWithCommands(std::string_view name)
{
    constexpr auto Values = std::to_array<std::string_view>({ "Prompt.lastExitCode" });
    return std::ranges::contains(Values, name);
}

InferredScheme const* BuiltinSchemes::value(std::string_view name)
{
    if (auto const known = _values.find(name); known != _values.end())
        return &known->second;
    if (auto const* const row = syntax::findRow(LanguageValues, name, &LanguageScheme::name))
        return &_values.emplace(name, schemeOf(*row, _unifier)).first->second;
    auto const* const function = _catalogue.findFunction(name);
    auto const* const property = _catalogue.findProperty(name);
    if (function == nullptr && property == nullptr)
        return nullptr;
    auto const& type = function == nullptr ? property->type : function->type;
    return &_values.emplace(name, _unifier.import(type)).first->second;
}

InferredScheme const* BuiltinSchemes::unionCase(std::string_view name)
{
    if (auto const known = _cases.find(name); known != _cases.end())
        return &known->second;
    auto const* const row = syntax::findRow(LanguageCases, name, &LanguageScheme::name);
    return row == nullptr ? nullptr : &_cases.emplace(name, schemeOf(*row, _unifier)).first->second;
}

InferredScheme const& BuiltinSchemes::conversion(typedtree::Primitive type)
{
    auto const [entry, isNew] = _conversions.try_emplace(type);
    if (isNew)
    {
        auto const number = _unifier.variable(Unifier::GenericLevel, AllNumbers);
        entry->second = { .type = _unifier.function(number, _unifier.primitive(type)),
                          .variables = { number } };
    }
    return entry->second;
}

} // namespace endo::frontend
