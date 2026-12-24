// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/EffectRules.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/Ownership.hpp>
#include <frontend/check/SessionPart.hpp>
#include <frontend/prompt/PromptScope.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

/// Whether a `&&` or `||` in a part divides the line, which only the types can tell.
enum class DividedByType : uint8_t
{
    No,
    /// The part is `a && b`, and `a` ends like a command instead of being true or false: it is a `result` or
    /// `unit`. Then `a` is a part of its own.
    Yes,
};

/// A part of a line that was checked.
struct CheckedPart
{
    std::optional<typedtree::Tree> tree; ///< Absent after an error.
    /// What later commands can use, by the names of typedtree::exportNamesOf(). After an error it still has
    /// all names that the part would define, but without types. Never null.
    std::shared_ptr<ModuleInterface const> interface;
    BroughtNames brought;                ///< What it imports and opens, also after an error.
    SessionUses uses;                    ///< What the tree holds on to.
    std::vector<Diagnostic> diagnostics; ///< What is wrong or suspicious.
    /// The part with its names and types, also after an error in them; for looking at a line. Nothing if it
    /// uses a name whose command did not run.
    std::optional<TypedFile> typed;
    Ownership ownership;      ///< Who finishes which value in it, if it has types.
    DividedByType divided {}; ///< Whether it has to be read again as several parts; it has no tree then.
    ModuleExports imported;   ///< The sessions whose names the part uses, and the modules that it imports.
};

/// Checks a part of a line, and turns it into a tree that can run.
/// @param file The part. Its name is empty if it was typed.
/// @param source The text that its places refer to, for hints.
/// @param part What the part is, and the name of its tree.
/// @param scope The names of earlier commands.
/// @param catalogue The built-in functions and types.
/// @param imported The modules that the part imports. One that is missing there is no error here; its name
/// then
///                 stands for something that did not run.
/// @param effects Whether to find out its effects. It declares none, so only what is written has to be right.
/// @param modules Whether the imported modules have no errors.
/// @return The tree, or why there is none.
[[nodiscard]] CheckedPart checkPart(syntax::File file,
                                    std::string_view source,
                                    SessionPart const& part,
                                    PromptScope const& scope,
                                    Catalogue const& catalogue,
                                    ModuleExports const& imported,
                                    EffectChecks effects = DefaultEffectChecks,
                                    ImportedModules modules = ImportedModules::Right);

/// Adds the sessions that define types.
/// @param types The types.
/// @param known The sessions that can define them.
/// @param sessions Receives those that do.
void addSessionsOf(typedtree::TypeTable const& types, ModuleExports const& known, ModuleExports& sessions);

/// @param names A part or session file, resolved.
/// @param imported The modules that it imports.
/// @return What it brings into scope.
[[nodiscard]] BroughtNames broughtBy(ResolvedFile const& names, ModuleExports const& imported);

/// @param source The text of a line or file.
/// @param place A place in it. An internal error can have none at all, which is line 0.
/// @return The text there; empty if there is no place, or if it has several lines.
[[nodiscard]] std::string_view textAt(std::string_view source, SourceRange const& place);

} // namespace endo::frontend
