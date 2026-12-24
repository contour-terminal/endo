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

CheckedFile checkFile(syntax::File file,
                      std::string_view source,
                      typedtree::FileKind kind,
                      PropertyAccess access,
                      Catalogue const& catalogue,
                      ModuleExports const& imported,
                      Diagnostics& diagnostics)
{
    auto const name = file.name;
    auto names = resolve(std::move(file), kind, catalogue, imported, diagnostics, access);
    auto typed = infer(std::move(names), catalogue, imported, diagnostics);
    checkExhaustiveness(typed, catalogue, imported, diagnostics);
    auto ownership = checkRules(typed, catalogue, imported, diagnostics);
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
    return { .typed = std::move(typed), .ownership = std::move(ownership) };
}

CheckedFile checkModuleFile(ImportedModule& module, Catalogue const& catalogue, ModuleExports const& imported)
{
    return checkFile(std::move(module.file),
                     module.source,
                     typedtree::FileKind::Module,
                     PropertyAccess::None,
                     catalogue,
                     imported,
                     module.diagnostics);
}

std::shared_ptr<ModuleInterface const> sharedInterfaceOf(TypedFile const& file,
                                                         Ownership const& ownership,
                                                         ImportedModule const& module,
                                                         ModuleExports const& imported)
{
    auto interface = readabilityOf(module.source) == Readable::Yes
                         ? interfaceOf(file, module.name, imported, &ownership)
                         : ModuleInterface {};
    interface.file = pathForMessage(module.path);
    return std::make_shared<ModuleInterface const>(std::move(interface));
}

void completeResult(CheckResult& result,
                    TypedFile const& file,
                    Ownership const& ownership,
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
    auto tree = lower(file, ownership, catalogue, imported, diagnostics, part);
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
