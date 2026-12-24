// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <utility>

#include <frontend/Utf8.hpp>
#include <frontend/check/Exhaustiveness.hpp>
#include <frontend/check/Lowering.hpp>
#include <frontend/check/ModuleCheck.hpp>
#include <frontend/check/Resolver.hpp>
#include <frontend/check/Rules.hpp>

namespace endo::frontend
{

namespace
{
    /// @param source The text of a file.
    /// @return The place of the first byte that is no UTF-8; nothing if there is none.
    [[nodiscard]] std::optional<SourceRange> findWrongByte(std::string_view source)
    {
        auto rest = source;
        if (rest.starts_with(ByteOrderMark))
            rest.remove_prefix(ByteOrderMark.size());
        auto line = uint32_t { 1 };
        auto column = uint32_t { 1 };
        while (!rest.empty())
        {
            auto const character = firstCharacterOf(rest);
            if (character.value == ReplacementCharacter && character.length == 1)
                return SourceRange {
                    .line = line, .column = column, .endLine = line, .endColumn = column + 1
                };
            rest.remove_prefix(character.length);
            ++column;
            if (character.value == U'\n')
            {
                ++line;
                column = 1;
            }
        }
        return std::nullopt;
    }
} // namespace

bool CheckResult::isCorrect() const
{
    return faultyModules.empty() && !haveErrors(diagnostics);
}

Readable readabilityOf(std::string_view source)
{
    return findWrongByte(source) ? Readable::No : Readable::Yes;
}

std::vector<Diagnostic> listOf(Diagnostics const& diagnostics)
{
    return diagnostics.all() | std::ranges::to<std::vector>();
}

bool haveErrors(std::span<Diagnostic const> diagnostics)
{
    return std::ranges::contains(diagnostics, Severity::Error, &Diagnostic::severity);
}

TypedFile checkFile(syntax::File file,
                    std::string_view source,
                    typedtree::FileKind kind,
                    FileAccess access,
                    Catalogue const& catalogue,
                    ModuleExports const& imported,
                    Diagnostics& diagnostics,
                    EarlierNames const* earlier)
{
    auto const name = file.name;
    auto names = resolve(std::move(file),
                         kind,
                         catalogue,
                         imported,
                         diagnostics,
                         access.properties,
                         earlier == nullptr ? nullptr : &earlier->table);
    names.sources = access.sources;
    auto known = imported;
    if (earlier != nullptr)
    {
        for (auto& binding: names.bindings)
            if (!binding.name.empty() && !binding.name.contains('.')
                && binding.visibility == syntax::Visibility::Private)
                binding.visibility = syntax::Visibility::Plain;
        names.unused.clear();
        known.insert_range(earlier->exportsFor(names));
        known.insert_range(earlier->records);
    }
    auto typed = infer(
        std::move(names), catalogue, known, diagnostics, earlier == nullptr ? nullptr : &earlier->types);
    checkExhaustiveness(typed, catalogue, known, diagnostics);
    checkRules(typed, catalogue, known, diagnostics);
    if (auto const place = findWrongByte(source))
    {
        // Nothing else is worth reporting, since the file can be of any kind.
        diagnostics = Diagnostics { name };
        diagnostics.error(*place, "this is not valid UTF-8", "save the file as UTF-8");
    }
    // A mistake can be the reason why nothing uses a name.
    if (!diagnostics.hasErrors())
        for (auto const& unused: typed.resolved.unused)
            diagnostics.warning(unused.range,
                                std::format("'{}' is never used", unused.name),
                                "remove it, or let its name begin with '_'");
    return typed;
}

TypedFile checkModuleFile(ImportedModule& module, Catalogue const& catalogue, ModuleExports const& imported)
{
    return checkFile(std::move(module.file),
                     module.source,
                     typedtree::FileKind::Module,
                     {},
                     catalogue,
                     imported,
                     module.diagnostics);
}

std::shared_ptr<ModuleInterface const> sharedInterfaceOf(TypedFile const& file,
                                                         ImportedModule const& module,
                                                         ModuleExports const& imported)
{
    auto interface = readabilityOf(module.source) == Readable::Yes ? interfaceOf(file, module.name, imported)
                                                                   : ModuleInterface {};
    interface.file = pathForMessage(module.path);
    return std::make_shared<ModuleInterface const>(std::move(interface));
}

void completeResult(CheckResult& result,
                    TypedFile const& file,
                    Catalogue const& catalogue,
                    ModuleExports const& imported,
                    SessionPart const* part)
{
    // What such a file seems to contain is not worth listing either, see checkFile().
    if (findWrongByte(result.source))
        return;
    result.notChecked = findNotChecked(file.resolved.file, file.resolved.kind);
    result.manualResources = findManualResources(file.resolved.file);
    if (!result.isCorrect())
        return;

    auto diagnostics = Diagnostics { result.file };
    auto tree = lower(file, catalogue, imported, diagnostics, part);
    for (auto const& diagnostic: diagnostics.all())
    {
        if (diagnostic.cause == DiagnosticCause::NotSupported)
            result.notChecked.push_back({ .range = diagnostic.range,
                                          .what = diagnostic.message,
                                          .kind = NotCheckedKind::NotSupported });
        else
            result.diagnostics.push_back(diagnostic);
    }
    std::ranges::stable_sort(result.notChecked, {}, &NotChecked::range);
    if (tree && !haveErrors(result.diagnostics))
        result.tree = std::make_shared<typedtree::Tree const>(*std::move(tree));
}

} // namespace endo::frontend
