// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstdint>
#include <format>
#include <optional>
#include <ranges>
#include <utility>

#include <frontend/Utf8.hpp>
#include <frontend/check/EffectInference.hpp>
#include <frontend/check/EffectRules.hpp>
#include <frontend/check/Endings.hpp>
#include <frontend/check/Exhaustiveness.hpp>
#include <frontend/check/Lowering.hpp>
#include <frontend/check/ModuleCheck.hpp>
#include <frontend/check/NotChecked.hpp>
#include <frontend/check/Reports.hpp>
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

void examineEffects(TypedFile& file,
                    Ownership const& ownership,
                    EffectStep const& step,
                    Catalogue const& catalogue,
                    ModuleExports const& imported,
                    Diagnostics& diagnostics)
{
    if (step.checks == EffectChecks::Off)
        return;
    if (step.modules == ImportedModules::Unreadable)
        return;
    // A module with an error in its types tells nothing about its effects. That is reported there.
    // Without an error anywhere, what a module does not tell counts as if it could do anything.
    if (step.modules == ImportedModules::Faulty
        && !std::ranges::all_of(imported | std::views::values,
                                [](auto const& module) { return knowsEffects(*module); }))
        return;
    auto reports = Reports {};
    file.endings = findEndings(file, catalogue, imported, reports);
    auto const isLoaded = step.place == EffectPlace::LoadedSession || step.place == EffectPlace::SessionPart;
    file.effects = inferEffects(file,
                                ownership,
                                file.endings,
                                catalogue,
                                imported,
                                isLoaded ? UnknownNames::AnyEffect : UnknownNames::Refused);
    // Who uses an effect can be in a statement that is missing, as in a module with errors.
    auto const modules = step.extent == FileExtent::Part ? ImportedModules::Faulty : step.modules;
    checkEffects({ .file = file, .catalogue = catalogue, .imported = imported, .part = nullptr },
                 *file.effects,
                 file.endings,
                 step.place,
                 modules,
                 reports);
    std::move(reports).moveTo(diagnostics);
}

std::optional<typedtree::EffectSet> topLevelEffectsOf(TypedFile const& file)
{
    return file.effects.transform(
        [](EffectsOfFile const& effects) { return effects.main.effects.own | effects.main.complete; });
}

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
                      FileAccess access,
                      Catalogue const& catalogue,
                      ModuleExports const& imported,
                      Diagnostics& diagnostics,
                      EffectStep effects,
                      EarlierNames const* earlier)
{
    auto const name = file.name;
    if (file.proof && kind == typedtree::FileKind::Session)
        diagnostics.error(file.proof->range,
                          "a session file runs without a proof, as the prompt does",
                          file.proof->wish == syntax::ProofWish::Required
                              ? "remove the line, or move the code to a module that has it"
                              : "remove the line");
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
    auto ownership = checkRules(typed, catalogue, known, diagnostics);
    if (auto const wrongByte = findWrongByte(source))
    {
        // Nothing else is worth reporting, since the file can be of any kind.
        diagnostics = Diagnostics { name };
        diagnostics.error(*wrongByte, "this is not valid UTF-8", "save the file as UTF-8");
    }
    // What has the wrong type can seem to have any effects, or none.
    if (!diagnostics.hasErrors())
        examineEffects(typed, ownership, effects, catalogue, known, diagnostics);
    // A mistake can be the reason why nothing uses a name.
    if (!diagnostics.hasErrors())
        for (auto const& unused: typed.resolved.unused)
            diagnostics.warning(unused.range,
                                std::format("'{}' is never used", unused.name),
                                "remove it, or let its name begin with '_'");
    return { .typed = std::move(typed), .ownership = std::move(ownership) };
}

CheckedFile checkModuleFile(ImportedModule& module,
                            Catalogue const& catalogue,
                            ModuleExports const& imported,
                            EffectStep effects)
{
    return checkFile(std::move(module.file),
                     module.source,
                     typedtree::FileKind::Module,
                     {},
                     catalogue,
                     imported,
                     module.diagnostics,
                     effects);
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
    auto const& source = file.resolved.file;
    result.effects = topLevelEffectsOf(file);
    result.waiting =
        file.effects ? findWaiting(source, file.resolved.kind, file.endings) : findClauses(source);
    result.unlimitedEffects = findUnlimitedEffects(source, file.resolved.kind, file.effects);
    result.manualResources = findManualResources(source);
    result.proof = source.proof;
    if (!result.isCorrect())
        return;

    auto diagnostics = Diagnostics { result.file };
    auto tree = lower(file, ownership, catalogue, imported, diagnostics, part);
    for (auto const& diagnostic: diagnostics.all())
    {
        if (diagnostic.cause == DiagnosticCause::NotSupported)
            result.notSupported.push_back({ .what = diagnostic.message, .range = diagnostic.range });
        else
            result.diagnostics.push_back(diagnostic);
    }
    std::ranges::stable_sort(result.notSupported, {}, &NotSupported::range);
    if (tree && !haveErrors(result.diagnostics))
        result.tree = std::make_shared<typedtree::Tree const>(*std::move(tree));
}

} // namespace endo::frontend
