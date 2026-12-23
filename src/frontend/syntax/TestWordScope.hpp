// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <ranges>
#include <string>
#include <string_view>
#include <variant>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/syntax/Table.hpp>
#include <frontend/syntax/WordScope.hpp>

/// Names in scope, for tests of the prompt's syntax.
namespace endo::frontend::syntax::testing
{

/// The library, and what a few simple definitions of the user bring. Nothing is parsed or checked, so the
/// start of a value has to tell its type.
class TestWordScope final: public WordScope
{
  public:
    /// @param definitions Definitions such as `let x = 1` or `let ll ...args = …`, divided by ` ; `.
    explicit TestWordScope(std::string_view definitions)
    {
        for (auto const definition: definitions | std::views::split(std::string_view { " ; " }))
            define(std::string_view { definition });
    }

    [[nodiscard]] WordMeaning meaningOf(std::string_view name) const override
    {
        if (auto const own = _names.find(name); own != _names.end())
            return own->second;
        // Nobody defines an unknown name, and PromptScope says nothing about its origin either.
        auto const kind = libraryKindOf(name);
        return kind == WordKind::Unknown ? WordMeaning {}
                                         : WordMeaning { .kind = kind, .origin = WordOrigin::Library };
    }

  private:
    void define(std::string_view definition)
    {
        /// How a definition starts, and what tells the kind of its name from the text behind that.
        struct Opening
        {
            std::string_view text;
            WordKind (*kindOf)(std::string_view definition);
            WordExport exported = WordExport::No;
        };

        constexpr auto Openings = std::to_array<Opening>({
            { .text = "let mut ", .kindOf = kindOf },
            { .text = "let export ", .kindOf = kindOf, .exported = WordExport::Yes },
            { .text = "let ", .kindOf = kindOf },
            { .text = "type ", .kindOf = typeKindOf },
            { .text = "import ", .kindOf = [](std::string_view) { return WordKind::Module; } },
        });
        auto const* const opening =
            findRowIf(Openings, [&](Opening const& row) { return definition.starts_with(row.text); });
        if (opening == nullptr)
            return;
        definition.remove_prefix(opening->text.size());
        auto const name = definition.substr(0, definition.find(' '));
        _names[std::string { name }] = { .kind = opening->kindOf(definition.substr(name.size())),
                                         .origin = WordOrigin::User,
                                         .exported = opening->exported };
    }

    /// @param definition The definition of a type behind its name.
    [[nodiscard]] static WordKind typeKindOf(std::string_view definition)
    {
        return definition.starts_with(" = {") ? WordKind::Type : WordKind::Function;
    }

    /// @param definition A definition behind its name.
    [[nodiscard]] static WordKind kindOf(std::string_view definition)
    {
        struct Form
        {
            std::string_view start;
            WordKind kind;
        };

        constexpr auto Forms = std::to_array<Form>({
            { .start = " = [", .kind = WordKind::List },
            { .start = " =", .kind = WordKind::Value },
            { .start = " ()", .kind = WordKind::UnitFunction },
            { .start = " ...", .kind = WordKind::VariadicFunction },
        });
        auto const* const form =
            findRowIf(Forms, [&](Form const& row) { return definition.starts_with(row.start); });
        return form == nullptr ? WordKind::Function : form->kind;
    }

    [[nodiscard]] static WordKind libraryKindOf(std::string_view name)
    {
        struct Case
        {
            std::string_view name;
            WordKind kind;
        };

        constexpr auto Cases = std::to_array<Case>({ { .name = "Error", .kind = WordKind::Function },
                                                     { .name = "None", .kind = WordKind::Value },
                                                     { .name = "Ok", .kind = WordKind::Function },
                                                     { .name = "Some", .kind = WordKind::Function } });
        auto const& catalogue = Catalogue::builtIn();
        if (auto const* const row = findRow(Cases, name, &Case::name))
            return row->kind;
        if (auto const* const function = catalogue.findFunction(name))
            return function->arity == 0 ? WordKind::Value : functionKindOf(function->type);
        constexpr auto NoFunctions = std::to_array(
            { typedtree::Primitive::Bool, typedtree::Primitive::Str, typedtree::Primitive::Unit });
        if (auto const primitive = primitiveNamed(name);
            primitive.has_value() && !std::ranges::contains(NoFunctions, *primitive))
            return WordKind::Function;
        if (isLanguageType(name) || catalogue.findType(name) != nullptr)
            return WordKind::Type;
        return catalogue.hasModule(name) ? WordKind::Module : WordKind::Unknown;
    }

    [[nodiscard]] static WordKind functionKindOf(Scheme const& scheme)
    {
        auto const* const function = std::get_if<typedtree::FunctionType>(&scheme.types[scheme.type]);
        if (function == nullptr)
            return WordKind::Value;
        auto const* const parameter =
            std::get_if<typedtree::PrimitiveType>(&scheme.types[function->parameter]);
        return parameter != nullptr && parameter->primitive == typedtree::Primitive::Unit
                   ? WordKind::UnitFunction
                   : WordKind::Function;
    }

    std::map<std::string, WordMeaning, std::less<>> _names;
};

} // namespace endo::frontend::syntax::testing
