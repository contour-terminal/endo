// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/check/LocalNames.hpp>
#include <frontend/check/NameErrors.hpp>
#include <frontend/check/NameLookup.hpp>
#include <frontend/check/Resolver.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

/// What stands on the right side of a definition.
enum class DefinitionKind : uint8_t
{
    Value,
    Function,
    Property,
};

/// A definition without `rec` that the current place is in.
struct OpenDefinition
{
    std::string_view name;  ///< A name that it defines.
    DefinitionKind kind {}; ///< What it is.
    /// Whether the current place is in the definition of this name, not in that of another in the same `let`.
    bool isCurrent = false;
    /// The local of that name outside of the definition. Another one is inside and hides the name.
    std::optional<Target> outside;
};

/// Whether arguments stand behind a name.
enum class IsCalled : uint8_t
{
    No,
    Yes,
};

/// Whether a name is assigned to.
enum class IsAssigned : uint8_t
{
    No,
    Yes,
};

/// The hint for names of the AI features.
inline constexpr auto NoAgent = std::string_view { "the AI features are not available yet" };

/// Explains what is wrong with names that refer to nothing.
class NameReporter
{
  public:
    /// @param lookup Finds the names outside of functions.
    /// @param locals The names in functions.
    /// @param catalogue The built-in names.
    /// @param access What the file can do with the properties of the shell.
    /// @param errors Receives the errors.
    /// All must outlive this object.
    NameReporter(NameLookup const& lookup,
                 LocalNames const& locals,
                 Catalogue const& catalogue,
                 PropertyAccess access,
                 NameErrors& errors):
        _lookup { lookup },
        _locals { locals },
        _catalogue { catalogue },
        _access { access },
        _errors { errors }
    {
    }

    /// Reports a name that was not found.
    /// @param range Its place.
    /// @param parts The name, split at its dots.
    /// @param kinds What it could have stood for.
    /// @param lookup What the search gave.
    /// @param open The definitions around the place, the innermost last.
    void report(SourceRange range,
                std::span<std::string_view const> parts,
                std::span<NameKind const> kinds,
                Lookup const& lookup,
                std::span<OpenDefinition const> open);

    /// Reports a type that stands where a value must.
    /// @param range Its place.
    /// @param parts Its name, split at its dots.
    /// @param type What the search gave.
    /// @param isCalled Whether it is used as a function.
    void reportTypeAsValue(SourceRange range,
                           std::span<std::string_view const> parts,
                           NameEntry const& type,
                           IsCalled isCalled);

    /// @param name A name that is not known.
    /// @return Whether it is a setting of the AI features, in a file that has properties of the shell. An
    ///         assignment to it is no mistake.
    [[nodiscard]] bool isAgentSetting(std::string_view name) const noexcept;

    /// Reports the former name of a property of the shell.
    /// @param range Its place.
    /// @param name A name that is not known.
    /// @param value What is assigned to it; null if it is read.
    /// @return Whether it is one.
    [[nodiscard]] bool reportFormerProperty(SourceRange range,
                                            std::string_view name,
                                            syntax::Expr const* value);

    /// Reports a case without its type that is assigned to a property, as in `Prompt.layout <- SingleLine`.
    /// @param range The place of the case.
    /// @param property The name of the property with its module.
    /// @param name A name that is not known.
    /// @return Whether it is a case of the property's type.
    [[nodiscard]] bool reportCase(SourceRange range, std::string_view property, std::string_view name);

    /// Reports the use of a property or of one of the SessionFunctions that is not possible in the file.
    /// @param range Its place.
    /// @param entry What the search gave for its name.
    /// @param isAssigned Whether it is assigned to; else it is read.
    /// @return Whether there is an error.
    [[nodiscard]] bool reportShellName(SourceRange range, NameEntry const& entry, IsAssigned isAssigned);

    /// Reports `import deploy` and `open text`, which are read as calls.
    /// @param call The call of a name that is not known.
    /// @return Whether it is one of them.
    [[nodiscard]] bool reportModuleWord(syntax::Call const& call);

    /// @param name A name that is not known.
    /// @return Whether it is more likely that of a program than a mistake.
    [[nodiscard]] bool isLikelyProgram(std::string_view name);

    /// @param name An unknown name.
    /// @return Whether nothing speaks against a program, such as a former function of this name. Unlike for
    ///         isLikelyProgram(), a known name can be close to it: `make` is no mistake for `take`.
    [[nodiscard]] bool canBeProgram(std::string_view name) const;

    /// @return The names that are unknown because of an error that has been reported, in the order of the
    ///         search.
    [[nodiscard]] std::span<LostName const> lostNames() const noexcept { return _lost; }

  private:
    /// So many names are compared with all others; more would take too long.
    static constexpr auto MaxSearches = std::size_t { 50 };

    /// @return Whether one more name can be compared with all others.
    [[nodiscard]] bool takeSearch();

    /// @return The visible name that is closest; empty if there is none. The first answer is kept.
    [[nodiscard]] std::string closestTo(std::string_view name, std::span<NameKind const> kinds);
    /// @return The length of the longest known name that `a-b-c` starts with, followed by a `-`; 0 if there
    /// is
    ///         none.
    [[nodiscard]] std::size_t knownStart(std::string_view name) const;
    [[nodiscard]] std::string separated(std::string_view name) const;
    [[nodiscard]] std::string moduleHint(std::string const& module, std::string_view name, bool isMember);
    void reportMissing(SourceRange range,
                       std::span<std::string_view const> parts,
                       std::span<NameKind const> kinds,
                       Lookup const& lookup);
    [[nodiscard]] bool reportSpecial(SourceRange range, std::string const& name);
    [[nodiscard]] bool reportOpen(SourceRange range,
                                  std::string_view name,
                                  std::span<OpenDefinition const> open);
    [[nodiscard]] bool isKnown(std::string_view name) const;

    NameLookup const& _lookup;
    LocalNames const& _locals;
    Catalogue const& _catalogue;
    PropertyAccess _access;
    NameErrors& _errors;
    std::map<std::pair<std::string, NameKind>, std::string> _closest; ///< The answers of closestTo().
    std::vector<LostName> _lost;                                      ///< See lostNames().
    std::size_t _searches = 0;                                        ///< The number of takeSearch().
};

/// @return The parts of a name, joined with dots.
[[nodiscard]] std::string joined(std::span<std::string_view const> parts);

/// @return A name, split at its dots.
[[nodiscard]] std::vector<std::string_view> partsOf(std::string_view name);

} // namespace endo::frontend
