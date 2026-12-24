// SPDX-License-Identifier: Apache-2.0
#include <cstdint>
#include <optional>
#include <ranges>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/BuiltinSchemes.hpp>
#include <frontend/check/DeclaredTypes.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Inferrer.hpp>
#include <frontend/check/TypeErrors.hpp>
#include <frontend/check/TypeOutput.hpp>
#include <frontend/check/Unifier.hpp>

namespace endo::frontend
{

TypedFile infer(ResolvedFile file,
                Catalogue const& catalogue,
                ModuleExports const& imported,
                Diagnostics& diagnostics)
{
    auto result = TypedFile { .resolved = std::move(file) };
    auto declared = DeclaredTypes {};
    auto unifier = Unifier { [&](TypeName const& type, TypeLimit limit) {
        return type.module == BuiltinModule ? builtinTypeMeets(catalogue, type, limit)
                                            : declared.meets(type, limit);
    } };
    auto errors = TypeErrors { unifier, result.resolved.misread };
    auto types = Inferrer { result.resolved, catalogue, imported, declared, unifier, errors }.run();
    writeTypes(result, types, declared, unifier, errors);
    result.commands = std::move(types.commands);
    std::move(errors).moveTo(diagnostics);
    return result;
}

namespace
{
    /// Gives the types that a file declares the name of its module, wherever a type has one of them as a
    /// part.
    class ModuleNamer
    {
      public:
        /// @param module The name; must outlive this object.
        explicit ModuleNamer(std::string const& module): _module { module } {}

        [[nodiscard]] Scheme operator()(Scheme const& scheme) const
        {
            auto named = Scheme { .types = {}, .type = scheme.type, .variables = scheme.variables };
            // A new name keeps different types different, so each one gets the same id again.
            for (auto const id: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(scheme.types.size())))
            {
                auto type = scheme.types[typedtree::TypeId { id }];
                if (auto* const own = std::get_if<typedtree::NamedType>(&type);
                    own != nullptr && own->module.empty())
                    own->module = _module;
                std::ignore = named.types.intern(std::move(type));
            }
            return named;
        }

        [[nodiscard]] std::optional<Scheme> operator()(std::optional<Scheme> const& scheme) const
        {
            return scheme.transform(*this);
        }

        [[nodiscard]] TypePart operator()(TypePart const& part) const
        {
            return { .name = part.name, .type = (*this)(part.type), .effects = part.effects };
        }

        [[nodiscard]] CaseParts operator()(CaseParts const& each) const
        {
            return { .name = each.name, .parts = (*this)(each.parts), .make = (*this)(each.make) };
        }

        [[nodiscard]] ConversionParts operator()(ConversionParts const& parts) const
        {
            return { .base = (*this)(parts.base),
                     .make = (*this)(parts.make),
                     .tryToMake = (*this)(parts.tryToMake),
                     .effects = parts.effects };
        }

        [[nodiscard]] TypeParts operator()(TypeParts const& type) const
        {
            return { .valueTypes = (*this)(type.valueTypes),
                     .definition = std::visit(
                         [&](auto const& parts) { return decltype(type.definition) { (*this)(parts) }; },
                         type.definition) };
        }

        template <typename Part>
        [[nodiscard]] std::vector<Part> operator()(std::vector<Part> const& parts) const
        {
            return parts | std::views::transform([&](Part const& part) { return (*this)(part); })
                   | std::ranges::to<std::vector>();
        }

      private:
        std::string const& _module;
    };
} // namespace

ModuleInterface interfaceOf(TypedFile const& file, std::string name, ModuleExports const& imported)
{
    auto interface = interfaceOf(file.resolved, std::move(name));
    auto const withModule = ModuleNamer { interface.name };
    for (auto& [valueName, value]: interface.values)
        if (auto const type = file.exports.find(valueName); type != file.exports.end())
            value.type = withModule(type->second);
    for (auto& [typeName, type]: interface.types)
        if (auto const parts = file.declared.find(typeName); parts != file.declared.end())
            type.parts = withModule(parts->second);
    for (auto const& module: imported | std::views::values)
        if (!std::ranges::contains(interface.imports, module))
            interface.imports.push_back(module);
    return interface;
}

} // namespace endo::frontend
