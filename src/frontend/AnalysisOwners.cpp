// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <optional>
#include <ranges>
#include <utility>
#include <variant>

#include <frontend/AnalysisOwners.hpp>
#include <frontend/check/OwnershipRemarks.hpp>
#include <frontend/check/Target.hpp>

namespace endo::frontend
{

namespace
{
    /// What is known about the owners of a symbol.
    struct SymbolOwners
    {
        ResultSources sources {};
        ValueKind kind {};
    };

    /// Finds that out by what the symbol stands for. Nothing is given for what has no owners to speak of.
    class OwnerFinder
    {
      public:
        OwnerFinder(Analysis const& analysis,
                    Ownership const& ownership,
                    Catalogue const& catalogue,
                    Symbol const& symbol):
            _analysis { analysis }, _ownership { ownership }, _catalogue { catalogue }, _symbol { symbol }
        {
        }

        [[nodiscard]] std::optional<SymbolOwners> find() const
        {
            // Nobody knows what a function in a record does.
            if (_symbol.kind == SymbolKind::Field)
                return SymbolOwners {};
            return _symbol.target ? std::visit(*this, *_symbol.target) : std::nullopt;
        }

        [[nodiscard]] std::optional<SymbolOwners> operator()(LocalRef const& /*ref*/) const
        {
            auto const names = _analysis.names();
            auto const definition = std::ranges::find_if(names, [&](NameAt const& name) {
                return name.symbol == &_symbol && name.role == NameRole::Definition && name.node;
            });
            return SymbolOwners { .sources = definition == names.end() ? ResultSources {}
                                                                       : sourcesAt(*definition->node) };
        }

        [[nodiscard]] std::optional<SymbolOwners> operator()(TopLevelRef const& ref) const
        {
            auto const& bindings = _analysis.typed().resolved.bindings;
            auto const& binding = bindings.at(static_cast<std::size_t>(ref.binding));
            if (_symbol.kind != SymbolKind::Property)
                return SymbolOwners { .sources = sourcesAt(binding.node) };
            auto const halfOf = [&](BindingKind kind) {
                return std::ranges::find_if(bindings, [&](ResolvedBinding const& each) {
                    return each.kind == kind && each.name == binding.name;
                });
            };
            auto const getter = halfOf(BindingKind::Getter);
            if (getter == bindings.end())
                return SymbolOwners { .kind = ValueKind::WriteOnly };
            return SymbolOwners { .sources = sourcesAt(getter->node),
                                  .kind = halfOf(BindingKind::Setter) == bindings.end()
                                              ? ValueKind::ReadOnly
                                              : ValueKind::ReadWrite };
        }

        [[nodiscard]] std::optional<SymbolOwners> operator()(ImportRef const& ref) const
        {
            auto const* const interface = _analysis.moduleNamed(ref.module);
            if (interface == nullptr)
                return std::nullopt;
            auto const value = interface->values.find(ref.name);
            return value == interface->values.end()
                       ? std::nullopt
                       : std::optional { SymbolOwners { .sources = value->second.sources,
                                                        .kind = value->second.kind } };
        }

        [[nodiscard]] std::optional<SymbolOwners> operator()(BuiltinRef const& ref) const
        {
            if (auto const* const property = _catalogue.findProperty(ref.name))
                return SymbolOwners { .kind = kindOf(property->property.form) };
            // What belongs to the language itself, such as `args`, has nobody to name, and `exit` gives
            // nothing.
            auto const* const function = isExit(Target { ref }) ? nullptr : _catalogue.findFunction(ref.name);
            return function == nullptr ? std::nullopt
                                       : std::optional { SymbolOwners { .sources = function->sources } };
        }

        /// A case only holds what it is given, and the rest has no values.
        template <typename Ref>
        [[nodiscard]] std::optional<SymbolOwners> operator()(Ref const& /*ref*/) const
        {
            return std::nullopt;
        }

      private:
        [[nodiscard]] static ValueKind kindOf(PropertyForm form)
        {
            switch (form)
            {
                case PropertyForm::Plain: return ValueKind::ReadWrite;
                case PropertyForm::Function: return ValueKind::WriteOnly;
                case PropertyForm::ReadOnly: return ValueKind::ReadOnly;
            }
            return ValueKind::ReadWrite;
        }

        /// @param node The pattern of a definition.
        /// @return What is known about the function there; that nobody knows if there is none, as for a
        ///         parameter or a `let mut`.
        [[nodiscard]] ResultSources sourcesAt(syntax::NodeId node) const
        {
            auto const known = _ownership.functions.find(node);
            return known == _ownership.functions.end() ? ResultSources {} : known->second;
        }

        Analysis const& _analysis;
        Ownership const& _ownership;
        Catalogue const& _catalogue;
        Symbol const& _symbol;
    };

    /// @return The type of a field, from that of a function that reads it.
    [[nodiscard]] Scheme fieldOf(Scheme reader)
    {
        if (auto const* const function = std::get_if<typedtree::FunctionType>(&reader.types[reader.type]))
            reader.type = function->result;
        return reader;
    }
} // namespace

std::vector<std::string> ownersOfSymbol(Analysis const& analysis,
                                        Ownership const& ownership,
                                        Catalogue const& catalogue,
                                        Symbol const& symbol,
                                        std::span<std::string const> parameters)
{
    auto type = analysis.typeOf(symbol);
    auto const owners = OwnerFinder { analysis, ownership, catalogue, symbol }.find();
    if (!type || !owners)
        return {};
    if (symbol.kind == SymbolKind::Field)
        type = fieldOf(*std::move(type));
    return ownershipRemarks(
        { .type = *type, .sources = owners->sources, .kind = owners->kind, .parameters = parameters },
        analysis.typed(),
        analysis.imported(),
        analysis.typed().ownedKinds);
}

} // namespace endo::frontend
