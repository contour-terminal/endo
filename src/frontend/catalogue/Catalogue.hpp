// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/LibraryFile.hpp>
#include <frontend/catalogue/OwnedKinds.hpp>
#include <frontend/catalogue/ResultSources.hpp>
#include <frontend/catalogue/ShellProperties.hpp>
#include <frontend/check/EffectScheme.hpp>
#include <frontend/check/Scheme.hpp>
#include <frontend/syntax/Natives.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

/// A built-in function or value.
struct CatalogueFunction
{
    std::string name; ///< The name, with its module, as in `Option.map`.
    /// The type. For a function written in Endo, the limits follow from its body, see Catalogue::load().
    Scheme type;
    /// The effects, as its head states them. Its body is not looked at.
    EffectScheme effects;
    uint32_t arity {}; ///< The number of parameters; 0 for a value.
    bool isNative {};  ///< Whether the runtime implements it. Otherwise it is written in Endo.
    /// Whose the values are that it gives. For a function written in Endo, this follows from its body, too.
    ResultSources sources;
    std::vector<typedtree::MarkKind> marks; ///< The marks that a call has, in the order of MarkKind.
    /// A private one is only for the calls that the lowering makes. A program cannot name it.
    syntax::Visibility visibility {};
    syntax::RunsOn runsOn {}; ///< Where it runs the functions that it takes.
};

/// A built-in type with a name of its own.
struct CatalogueType
{
    std::string name;                       ///< The name.
    syntax::TypeDecl const* declaration {}; ///< What it is made of; null if it has no visible parts.
    std::string closedBy;                   ///< The function that closes a value; empty: not disposable.
    typedtree::TypeTable types = {};        ///< What `fields` refers to.
    /// The types of the fields of a record, in the order of its declaration; empty for any other type.
    std::vector<typedtree::TypeId> fields;
    uint32_t parameters = 0; ///< The number of type parameters, if it has no visible parts.
    bool isOwned = false;    ///< Whether each value has one owner, see OwnTypes.
};

/// A property of the shell with its type.
struct CatalogueProperty
{
    ShellProperty property; ///< What the table says about it.
    Scheme type;            ///< Its type.
};

/// What the body of a function shows that its head does not state.
struct BodyFacts
{
    std::vector<std::vector<TypeLimit>> variables; ///< The limits of its type variables.
    ResultSources sources;                         ///< Whose the values are that it gives.

    bool operator==(BodyFacts const&) const = default;
};

/// These facts, above all the limits of the type variables, by the names of the functions.
using FunctionLimits = std::map<std::string, BodyFacts, std::less<>>;

/// What Catalogue::load() does with a function written in Endo that has no entry in the limits.
enum class MissingLimits : uint8_t
{
    Allowed, ///< It has no limits. Only for who finds the limits out: `sort` would sort functions.
    Refused, ///< That is an error.
};

/// Who can name the private functions of a catalogue.
enum class PrivateFunctions : uint8_t
{
    Hidden,     ///< Nobody.
    ForLibrary, ///< The files of the library itself, while they are checked.
};

struct EmbeddedCatalogue;

/// The built-in functions and types. The type checker takes them from here, and the code generator
/// implements them under the same names.
class Catalogue
{
  public:
    /// Reads library files. One that ends with `.endoi` describes what the runtime implements, any other
    /// is written in Endo. The names in `Prelude.endo` stand for themselves; those in another file `X.endo`
    /// start with `X.`
    /// @param files The files. They can use each other's types.
    /// @param limits What the bodies of functions written in Endo need. They are not looked at here, but by
    ///               checkLibrary().
    /// @param properties The properties of the shell. The files must have their types.
    /// @param missing What to do about a function that is not in the limits.
    /// @param privates Who can name the private functions.
    /// @return The catalogue, or all errors, each with its file and place. The line of an error in a property
    ///         is its number in `properties`, counted from 1.
    [[nodiscard]] static std::expected<Catalogue, std::vector<Diagnostic>> load(
        std::span<LibraryFile const> files,
        FunctionLimits const& limits = {},
        std::span<ShellProperty const> properties = {},
        MissingLimits missing = MissingLimits::Allowed,
        PrivateFunctions privates = PrivateFunctions::Hidden);

    /// @return Who can name the private functions.
    [[nodiscard]] PrivateFunctions privateFunctions() const noexcept { return _privates; }

    /// Makes a catalogue of the tables that endo-write-catalogue has written, without reading a library file.
    /// @param embedded The tables.
    /// @return The same catalogue that load() gave to that tool; or errors in the declarations of the types.
    [[nodiscard]] static std::expected<Catalogue, std::vector<Diagnostic>> restore(
        EmbeddedCatalogue const& embedded);

    /// @return The catalogue of the files in src/runtime/library, which are part of the program.
    [[nodiscard]] static Catalogue const& builtIn();

    /// @param name A name with its module.
    /// @return The function or value, or null if there is none.
    [[nodiscard]] CatalogueFunction const* findFunction(std::string_view name) const;

    /// @param name The name of a type.
    /// @return The type, or null if there is none. Types such as `i64` and `list` are not in the catalogue.
    [[nodiscard]] CatalogueType const* findType(std::string_view name) const;

    /// @return The kinds of values that somebody has to finish. They stay where they are as long as the
    ///         catalogue or one that it was moved to is there.
    [[nodiscard]] OwnedKinds const& ownedKinds() const noexcept { return _ownedKinds; }

    /// @return Those of them that follow the rules for resources, such as open files.
    [[nodiscard]] OwnedKinds const& resourceKinds() const noexcept { return _resourceKinds; }

    /// @param name A name with its module.
    /// @return The property of the shell, or null if there is none.
    [[nodiscard]] CatalogueProperty const* findProperty(std::string_view name) const;

    /// @return All properties of the shell, sorted by name.
    [[nodiscard]] auto properties() const { return std::views::values(_properties); }

    /// @return All functions and values, sorted by name.
    [[nodiscard]] auto functions() const { return std::views::values(_functions); }

    /// @return All types in the catalogue, sorted by name.
    [[nodiscard]] auto types() const { return std::views::values(_types); }

    /// @param name A name such as `Option`.
    /// @return Whether there are functions or values whose names start with it and a dot.
    [[nodiscard]] bool hasModule(std::string_view name) const;

  private:
    PrivateFunctions _privates = PrivateFunctions::Hidden; ///< Who can name the private functions.
    class Loader;

    Catalogue() = default;

    std::vector<syntax::StmtPtr> _declarations; ///< What the types point to.
    std::map<std::string, CatalogueFunction, std::less<>> _functions;
    std::map<std::string, CatalogueType, std::less<>> _types;
    std::map<std::string, CatalogueProperty, std::less<>> _properties;
    OwnedKinds _ownedKinds;
    OwnedKinds _resourceKinds;
};

/// @param file The name of a library file that is written in Endo.
/// @param name The name of a function in it, as in `Option.map`.
/// @return The name of the function in the catalogue.
[[nodiscard]] std::string libraryNameOf(std::string_view file, std::string_view name);

/// @param name The name of a type.
/// @return The type without parts that has this name, if there is one.
[[nodiscard]] std::optional<typedtree::Primitive> primitiveNamed(std::string_view name);

/// @return The names of the types that are a part of the language, such as `i64` and `list`.
[[nodiscard]] std::vector<std::string_view> languageTypes();

/// @param name The name of a type.
/// @return Whether it is a part of the language. Such a type is not in the catalogue.
[[nodiscard]] bool isLanguageType(std::string_view name);

/// What replaces a function that was removed.
enum class ReplacementKind : uint8_t
{
    Function, ///< A function in the catalogue.
    Field,    ///< A field of a record; the replacement shows how it is read.
    Advice,   ///< No single thing; the replacement is what to do, in words.
};

/// A function that Endo had before, and what replaces it.
struct RemovedFunction
{
    std::string_view name;        ///< The name.
    std::string_view replacement; ///< What to write instead: the name of a function, as in `md.content`, or
                                  ///< what to do.
    ReplacementKind kind {};      ///< Which of them it is.
};

/// @return All of them, for error messages.
[[nodiscard]] std::span<RemovedFunction const> removedFunctions() noexcept;

} // namespace endo::frontend
