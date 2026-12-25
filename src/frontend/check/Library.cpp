// SPDX-License-Identifier: Apache-2.0
#include <cstddef>
#include <expected>
#include <filesystem>
#include <iterator>
#include <map>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/check/EffectInference.hpp>
#include <frontend/check/EffectRules.hpp>
#include <frontend/check/Endings.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/OwnedValues.hpp>
#include <frontend/check/Resolver.hpp>
#include <frontend/check/RuleParts.hpp>
#include <frontend/check/ValueSources.hpp>
#include <frontend/syntax/Parser.hpp>

namespace endo::frontend
{

namespace
{
    [[nodiscard]] std::vector<Diagnostic> all(Diagnostics const& diagnostics)
    {
        return diagnostics.all() | std::ranges::to<std::vector>();
    }
} // namespace

std::expected<CheckedLibrary, std::vector<Diagnostic>> checkLibrary(std::span<LibraryFile const> files,
                                                                    std::span<ShellProperty const> properties)
{
    // First as a whole, since this reports what is wrong with the declarations.
    if (auto loaded = Catalogue::load(files, {}, properties); !loaded)
        return std::unexpected { std::move(loaded).error() };

    auto limits = FunctionLimits {};
    auto checked = std::vector<CheckedLibraryFile> {};
    for (auto const count: std::views::iota(std::size_t { 0 }, files.size()))
    {
        auto const& file = files[count];
        if (std::filesystem::path { file.name }.extension() == ".endoi")
            continue;
        auto catalogue = Catalogue::load(
            files.first(count), limits, {}, MissingLimits::Allowed, PrivateFunctions::ForLibrary);
        if (!catalogue)
            return std::unexpected { std::move(catalogue).error() };

        auto diagnostics = Diagnostics { file.name };
        auto resolved = resolve(syntax::parse(file.content, file.name, diagnostics),
                                typedtree::FileKind::Module,
                                *catalogue,
                                {},
                                diagnostics);
        auto typed = infer(std::move(resolved), *catalogue, {}, diagnostics);
        if (!diagnostics.all().empty())
            return std::unexpected { all(diagnostics) };
        auto values = OwnedValues {
            { .file = typed, .catalogue = *catalogue, .imported = {}, .part = nullptr, .ownership = nullptr }
        };
        auto const sources = ValueSources { typed, values }.functions();
        auto nodes = std::map<std::string, syntax::NodeId, std::less<>> {};
        for (auto const& [binding, name]:
             std::views::zip(typed.resolved.bindings, interfaceNamesOf(typed.resolved)))
            if (name && binding.kind != BindingKind::Setter)
                nodes.insert_or_assign(*name, binding.node);
        for (auto const& [name, type]: typed.exports)
        {
            auto const node = nodes.find(name);
            auto const known = node == nodes.end() ? sources.end() : sources.find(node->second);
            limits.emplace(
                libraryNameOf(file.name, name),
                BodyFacts { .variables = type.variables,
                            .sources = known == sources.end() ? ResultSources {} : known->second });
        }
        checked.push_back({ .name = file.name, .file = std::move(typed) });
    }
    return Catalogue::load(files, limits, properties).transform([&](Catalogue catalogue) {
        return CheckedLibrary { .catalogue = std::move(catalogue),
                                .files = std::move(checked),
                                .limits = std::move(limits) };
    });
}

std::vector<Diagnostic> checkLibraryEffects(CheckedLibrary const& library)
{
    auto found = std::vector<Diagnostic> {};
    for (auto const& [name, file]: library.files)
    {
        auto reports = Reports {};
        auto const endings = findEndings(file, library.catalogue, {}, reports);
        // The tests of the library look for mistakes about owners.
        auto aboutOwners = Reports {};
        auto const noImports = ModuleExports {};
        auto input = RuleInput { .file = file,
                                 .catalogue = library.catalogue,
                                 .imported = noImports,
                                 .part = nullptr,
                                 .ownership = nullptr };
        auto const ownership = findOwnership(input, aboutOwners);
        input.ownership = &ownership;
        checkEffects(input,
                     inferEffects(file, ownership, endings, library.catalogue, {}),
                     endings,
                     EffectPlace::Library,
                     ImportedModules::Right,
                     reports);
        auto diagnostics = Diagnostics { name };
        std::move(reports).moveTo(diagnostics);
        found.append_range(all(diagnostics));
    }
    return found;
}

CheckedLibrary const& builtInLibrary()
{
    // The files are a part of the program and tested, so an error in them is one of the programmer.
    static auto const library = checkLibrary(embeddedLibraryFiles(), ShellProperties).value();
    return library;
}

} // namespace endo::frontend
