// SPDX-License-Identifier: Apache-2.0
#include <ranges>
#include <utility>

#include <frontend/check/CommandWords.hpp>
#include <frontend/check/Lowerer.hpp>
#include <frontend/check/Lowering.hpp>

namespace endo::frontend
{

std::optional<typedtree::Tree> lower(TypedFile const& file,
                                     Catalogue const& catalogue,
                                     ModuleExports const& imported,
                                     Diagnostics& diagnostics)
{
    if (!areBracesCorrect(file.resolved.file, diagnostics))
        return std::nullopt;
    return Lowerer { file, catalogue, imported, diagnostics }.run();
}

std::expected<std::vector<typedtree::Tree>, std::vector<Diagnostic>> lowerLibrary(
    CheckedLibrary const& library)
{
    auto trees = std::vector<typedtree::Tree> {};
    for (auto const& [name, file]: library.files)
    {
        auto diagnostics = Diagnostics { name };
        auto tree = lower(file, library.catalogue, {}, diagnostics);
        if (!tree)
            return std::unexpected { diagnostics.all() | std::ranges::to<std::vector>() };
        trees.push_back(*std::move(tree));
    }
    return trees;
}

} // namespace endo::frontend
