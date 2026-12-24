// SPDX-License-Identifier: Apache-2.0
#include <format>
#include <ranges>
#include <string>
#include <utility>

#include <frontend/check/CommandWords.hpp>
#include <frontend/check/Lowerer.hpp>
#include <frontend/check/Lowering.hpp>
#include <typedtree/Text.hpp>
#include <typedtree/Validator.hpp>

namespace endo::frontend
{

std::optional<typedtree::Tree> lower(TypedFile const& file,
                                     Catalogue const& catalogue,
                                     ModuleExports const& imported,
                                     Diagnostics& diagnostics,
                                     SessionPart const* part,
                                     std::string moduleName)
{
    if (!areWordsCorrect(file.resolved.file, diagnostics))
        return std::nullopt;
    return Lowerer { file, catalogue, imported, diagnostics, part, std::move(moduleName) }.run();
}

std::optional<typedtree::Tree> finishTree(typedtree::Tree tree, Diagnostics& diagnostics)
{
    if (auto const errors = typedtree::validate(tree); !errors.empty())
    {
        auto const& [message, where] = errors.front();
        diagnostics.error(where && tree.contains(*where) ? tree.expr(*where).range : SourceRange {},
                          std::format("internal error: the typed tree is wrong: {}", message),
                          "this is a mistake in endo, please report it");
        return std::nullopt;
    }
    // A mark is made before the node that has it, and that behind its children.
    typedtree::numberMarks(tree);
    return tree;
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
