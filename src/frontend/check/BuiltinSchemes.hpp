// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Unifier.hpp>
#include <typedtree/Effects.hpp>

namespace endo::frontend
{

/// Tells what is known about the types of the catalogue, see NamedTypeRule.
/// @param catalogue The types.
/// @param type One of them.
/// @param limit Comparable, Ordered or FunctionFree.
/// @return Whether the type meets it.
[[nodiscard]] bool builtinTypeMeets(Catalogue const& catalogue, TypeName const& type, TypeLimit limit);

/// @param name A name that is a part of the language: `ref`, `force`, `args`, or one of the cases `Some`,
/// `None`,
///             `Ok` and `Error`.
/// @return What its use or call does; nothing for any other name.
[[nodiscard]] std::optional<typedtree::EffectSet> effectsOfLanguageName(std::string_view name);

/// @param name A function of the catalogue that takes values of any type.
/// @return Whether it makes a text of them, which shows the content of refs.
[[nodiscard]] bool makesText(std::string_view name);

/// @param name A value of the catalogue.
/// @return Whether it can be another one after each command, so that reading it has the effect `state`. The
/// type
///         of a value has no arrow that could say so.
[[nodiscard]] bool changesWithCommands(std::string_view name);

/// The types of all built-in names. Each one is made when it is first asked for.
class BuiltinSchemes
{
  public:
    /// @param catalogue The built-in functions; must outlive this object.
    /// @param unifier Receives the types; must outlive this object.
    BuiltinSchemes(Catalogue const& catalogue, Unifier& unifier):
        _catalogue { catalogue }, _unifier { unifier }
    {
    }

    /// @param name A function, value or property of the catalogue, or a value of the language such as `ref`.
    /// @return Its type, or null if there is none.
    [[nodiscard]] InferredScheme const* value(std::string_view name);

    /// @param name A case of a type of the language: `Some`, `None`, `Ok` or `Error`.
    /// @return Its type as a function or value, or null if there is none.
    [[nodiscard]] InferredScheme const* unionCase(std::string_view name);

    /// @param type A number type.
    /// @return The type of the function that converts any number to it.
    [[nodiscard]] InferredScheme const& conversion(typedtree::Primitive type);

  private:
    using Cache = std::map<std::string, InferredScheme, std::less<>>;

    Catalogue const& _catalogue;
    Unifier& _unifier;
    Cache _values;
    Cache _cases;
    std::map<typedtree::Primitive, InferredScheme> _conversions;
};

} // namespace endo::frontend
