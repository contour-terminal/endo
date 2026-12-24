// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstdint>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/BuiltinSchemes.hpp>
#include <frontend/check/DeclaredTypes.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Inferrer.hpp>
#include <frontend/check/Ownership.hpp>
#include <frontend/check/SessionPart.hpp>
#include <frontend/check/TypeErrors.hpp>
#include <frontend/check/TypeOutput.hpp>
#include <frontend/check/Unifier.hpp>

namespace endo::frontend
{

namespace
{
    /// `None` or `[]` alone at the prompt is only shown, so it does not matter which type its missing part
    /// has. A function is no value that can be shown, and says that it needs an argument.
    /// @param file The part that was typed.
    void closeBareValue(syntax::File const& file,
                        InferredTypes const& types,
                        Unifier& unifier,
                        TypeErrors& errors)
    {
        auto const* const line = file.statements.size() == 1
                                     ? std::get_if<syntax::ExprStmt>(&file.statements.front()->node)
                                     : nullptr;
        auto const type = line == nullptr ? std::nullopt : types.typeOf[std::to_underlying(line->expr->id)];
        if (!type)
            return;
        auto const isOpen = [&](TermId part) {
            return unifier.kind(part) == TermKind::Variable;
        };
        auto const parts = unifier.partsFirst(*type);
        if (unifier.kind(unifier.resolve(*type)) == TermKind::Function && std::ranges::any_of(parts, isOpen))
        {
            auto write = TermWriter { unifier };
            errors.report(line->expr->range, missingArgumentMessage(*line->expr, write(*type)));
            unifier.giveUp(*type);
            return;
        }
        for (auto const part: parts)
            if (isOpen(part))
                // If that does not fit, the type stays unknown, which is reported.
                std::ignore = unifier.unify(part, unifier.primitive(typedtree::Primitive::Unit));
    }
} // namespace

TypedFile infer(ResolvedFile file,
                Catalogue const& catalogue,
                ModuleExports const& imported,
                Diagnostics& diagnostics,
                std::set<TypeName> const* shown)
{
    auto result = TypedFile { .resolved = std::move(file) };
    auto declared = DeclaredTypes { shown };
    auto unifier = Unifier { [&](TypeName const& type, TypeLimit limit) {
                                return type.module == BuiltinModule ? builtinTypeMeets(catalogue, type, limit)
                                                                    : declared.meets(type, limit);
                            },
                             [&](TypeName const& type) { return declared.textOf(type); } };
    auto errors = TypeErrors { unifier, result.resolved.misread };
    auto types = Inferrer { result.resolved, catalogue, imported, declared, unifier, errors }.run();
    if (shown != nullptr && result.resolved.file.name.empty())
        closeBareValue(result.resolved.file, types, unifier, errors);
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
            return { .name = part.name, .type = (*this)(part.type) };
        }

        [[nodiscard]] CaseParts operator()(CaseParts const& each) const
        {
            return { .name = each.name, .parts = (*this)(each.parts), .make = (*this)(each.make) };
        }

        [[nodiscard]] ConversionParts operator()(ConversionParts const& parts) const
        {
            return { .base = (*this)(parts.base),
                     .make = (*this)(parts.make),
                     .tryToMake = (*this)(parts.tryToMake) };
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

ModuleInterface interfaceOf(TypedFile const& file,
                            std::string name,
                            ModuleExports const& imported,
                            Ownership const* ownership)
{
    auto interface = interfaceOf(file.resolved, std::move(name));
    auto const withModule = ModuleNamer { interface.name };
    for (auto& [valueName, value]: interface.values)
        if (auto const type = file.exports.find(valueName); type != file.exports.end())
            value.type = withModule(type->second);
    if (ownership != nullptr)
        for (auto& [valueName, value]: interface.values)
            if (auto const known = ownership->functions.find(valueName); known != ownership->functions.end())
                value.sources = known->second;
    for (auto& [typeName, type]: interface.types)
        if (auto const parts = file.declared.find(typeName); parts != file.declared.end())
            type.parts = withModule(parts->second);
    for (auto const& module: imported | std::views::values)
        if (!std::ranges::contains(interface.imports, module))
            interface.imports.push_back(module);
    return interface;
}

} // namespace endo::frontend
