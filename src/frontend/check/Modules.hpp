// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <frontend/catalogue/OwnedKinds.hpp>
#include <frontend/catalogue/ResultSources.hpp>
#include <frontend/check/EffectScheme.hpp>
#include <frontend/check/Scheme.hpp>
#include <frontend/check/TypeConditions.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace core::platform
{
class FileSystem;
}

namespace endo::frontend
{

// {{{ What a module offers

/// What a name of a module stands for.
enum class ValueKind : uint8_t
{
    Value,     ///< A function or value.
    ReadOnly,  ///< A property with only a `get`.
    WriteOnly, ///< A property with only a `set`.
    ReadWrite, ///< A property with both.
};

/// The answer to a question about a name.
enum class Answer : uint8_t
{
    NotKnown, ///< Nobody has looked.
    No,
    Yes,
};

/// @return Whether an answer has to be taken for a Yes: also if it is not known.
[[nodiscard]] constexpr bool mayBe(Answer answer) noexcept
{
    return answer != Answer::No;
}

/// The effects of a function, value or property.
struct ValueEffects
{
    EffectScheme type; ///< Those in its type.
    /// What reading it does: for a property its `get`, for a `let mut` the effect `state`, and nothing for
    /// any other name. A missing one counts as NotKnownEffects.
    std::optional<LatentEffects> get;
    std::optional<LatentEffects> set; ///< For a property, the same for writing it.
};

/// A function or value of a module.
struct ModuleValue
{
    syntax::Visibility visibility {}; ///< Whether other files can use it.
    ValueKind kind {};                ///< What it is.
    uint32_t arity = 0;               ///< The number of its parameters; 0 for a value, 1 for a property.
    /// The number of parameters in front of `...rest`; nothing if the function has no such parameter.
    std::optional<uint32_t> fixedArguments;
    bool isMutable = false; ///< Whether later commands can assign to it. Only values of a session.
    /// Its type; for a property that of its value. Nothing before the types are inferred, and if it has an
    /// error.
    std::optional<Scheme> type;
    std::optional<ValueEffects> effects; ///< Its effects. Nothing counts as NotKnownEffects.
    /// Whether its definition has a condition that its type does not show, in a clause or in a written type;
    /// or whether it can give out a function that has one.
    Answer conditions {};
    /// Whether its code reaches a loop or recursion that ends only if a proof confirms its measure, see
    /// Ending::WaitsForProof.
    Answer waitsForProof {};
    /// What its code does itself, or by what it calls declares, although it does not declare it; for a
    /// property, both halves. That is an error in the module, but who uses the name does it too.
    typedtree::EffectSet undeclared;
    /// Whether it has effects that are neither in its type nor in `undeclared`: Yes if its code reaches
    /// something that does more than it declares, also in another module. NotKnown if a function is given
    /// where its effects are not allowed, or if it is not known for what it reaches.
    Answer furtherEffects {};
    /// Whose the values are that it gives, if it is a function or property that can be read, see
    /// Ownership::functions. Before that is found out, nobody is sure.
    ResultSources sources;
    /// Of a function that only runs a command with the words that it gets: see WordScope::commandOf().
    std::string command;
};

/// What a type is.
enum class TypeForm : uint8_t
{
    Other,  ///< One of the language that is none of the others, as `str` or `list`.
    Number, ///< A number type.
    Record, ///< A record.
    Union,  ///< A union.
    Named,  ///< A name for another type, its base; often with a condition.
};

/// @return Whether the name of such a type is also a function that converts to it, `f64 n` or `Port x`.
[[nodiscard]] constexpr bool isCallable(TypeForm form) noexcept
{
    return form == TypeForm::Number || form == TypeForm::Named;
}

/// What a parameter of a type stands for.
enum class ParameterKind : uint8_t
{
    Type,  ///< A type, as `'a`.
    Value, ///< A value, as `'n: i64`.
};

/// A field of a record, or something that a case of a union holds.
struct TypePart
{
    std::string name; ///< Its name; can be empty in a case.
    /// Its type, as that of a function that takes a value of the whole type and returns the part. Nothing if
    /// it has an error.
    std::optional<Scheme> type;
    EffectScheme effects; ///< The effects in the type of the part, without the function around it.
};

/// What a case of a union is made of.
struct CaseParts
{
    std::string name;            ///< Its name.
    std::vector<TypePart> parts; ///< What it holds.
    std::optional<Scheme> make;  ///< Its type as a function or value; nothing after an error.
};

/// What a named type can be converted from and to. Each is nothing after an error.
struct ConversionParts
{
    std::optional<Scheme> base;      ///< Of a function that takes a value and returns it as one of the base.
    std::optional<Scheme> make;      ///< Of the function `Port`.
    std::optional<Scheme> tryToMake; ///< Of the function `tryPort`.
    EffectScheme effects;            ///< The effects in the base type, without a function around it.
};

/// What a type is made of. In a TypedFile, the types of the file itself have an empty module; in a
/// ModuleInterface they have its name.
struct TypeParts
{
    /// For each parameter that stands for a value the type of that; nothing for the others.
    std::vector<std::optional<Scheme>> valueTypes;
    std::variant<std::vector<TypePart>, std::vector<CaseParts>, ConversionParts>
        definition; ///< The fields of a record, the cases of a union, or the functions of a named type.
};

/// A type of a module.
struct ModuleType
{
    TypeForm form {};                      ///< What it is.
    std::vector<ParameterKind> parameters; ///< What its parameters stand for.
    std::vector<std::string> cases;        ///< Its cases; none if it is no union.
    TypeConditions conditions;             ///< Which of its values have to fulfil a condition.
    /// What it is made of. Nothing before the types are inferred, and if its declaration has an error.
    std::optional<TypeParts> parts;
    bool isCollected = false; ///< Whether it is marked with `gc`, see syntax::TypeDecl::collected.
    bool isOwned = false;     ///< Whether it is marked with `own`, see syntax::TypeDecl::owned.
    /// The function behind `closed by`; nothing if there is none, or before the types are inferred.
    std::optional<OwnedKind> kind;
    std::set<std::string> changingFields; ///< Its fields with `mut`.
};

/// What other files can know about a module.
struct ModuleInterface
{
    std::string name; ///< Its name in the whole program, see ImportedModule::name.
    /// Its functions and values, the private ones too. In an inline module a name starts with that of the
    /// module, as in `Inner.x`.
    std::map<std::string, ModuleValue, std::less<>> values;
    /// Its types. The names are like those of values.
    std::map<std::string, ModuleType, std::less<>> types;
    /// Names that it would define if it had no errors, see syntax::ErrorStmt. Their use is no further error.
    std::vector<std::string> lostNames;
    /// The modules that it imports itself. Its types and functions can mention their types, whether or not
    /// the file at hand imports them too.
    std::vector<std::shared_ptr<ModuleInterface const>> imports;
    std::string file; ///< Its file for messages; empty if nobody has said it, and for a session.
};

/// The mark in the names of sessions, such as `session:17`. No module has it in its name.
inline constexpr auto SessionMark = ':';

/// @param module The name of a module or session in the whole program.
/// @return Whether it is an earlier command.
[[nodiscard]] constexpr bool isSession(std::string_view module) noexcept
{
    return module.contains(SessionMark);
}

/// @param exported A name as others import it. The second `x` of a session is `x:2`.
/// @return The name as it is written.
[[nodiscard]] constexpr std::string_view writtenName(std::string_view exported) noexcept
{
    return exported.substr(0, exported.find(SessionMark));
}

/// The modules that a file imports, by their names in that file. A module that is imported under two names is
/// there twice, with the same interface. A failed import is not there; it has been reported.
using ModuleExports = std::map<std::string, std::shared_ptr<ModuleInterface const>, std::less<>>;

/// @return Whether the effects of everything in a module are known. Where it is wrong, they are not.
[[nodiscard]] bool knowsEffects(ModuleInterface const& module);

// }}}
// {{{ Where modules come from

/// Where a module was found.
enum class ModulePlace : uint8_t
{
    NextToImporter, ///< In the folder of the file that imports it, or below that.
    SearchPath,     ///< In one of the search paths, or below it.
    NextToRealFile, ///< The importing file is a link, and it is next to the file behind that, or below.
};

/// The source of a module.
struct LoadedModule
{
    std::string name;           ///< The name that was asked for.
    std::filesystem::path path; ///< The file, as ModuleSource::canonical() gives it.
    ModulePlace place {};       ///< Where it was found.
    std::string source;         ///< Its text.
    /// The file as it was found, with links; its own imports are looked for from here. Empty: the same as
    /// `path`.
    std::filesystem::path location;
    /// The name of a `.endoi` beside it that `endo check --signatures` has not written, and that nothing
    /// reads; empty if there is none.
    std::string interfaceFile;
};

/// Why a module could not be loaded.
struct ImportError
{
    std::string message; ///< What is wrong.
    std::vector<std::filesystem::path>
        searched;     ///< The files that were looked for, if none of them is there.
    std::string hint; ///< What to write instead; empty if there is no suggestion.
};

/// @param path The path of a file.
/// @return Its text for a message, in UTF-8 and with `/` on every platform.
[[nodiscard]] std::string pathForMessage(std::filesystem::path const& path);

/// Finds modules.
class ModuleSource
{
  public:
    ModuleSource() = default;
    ModuleSource(ModuleSource const&) = delete;
    ModuleSource(ModuleSource&&) = delete;
    ModuleSource& operator=(ModuleSource const&) = delete;
    ModuleSource& operator=(ModuleSource&&) = delete;
    virtual ~ModuleSource() = default;

    /// Looks next to the importing file first, then in the search paths. If that file is a link, the folder
    /// of the real file comes before that of the link. The name of the file must match exactly, also on a
    /// file system that ignores case. Only a letter with an accent can be stored in another way, as one
    /// character or as two.
    /// @param moduleName The name as in the program. `Tools.Text` is the file `Tools/Text.endo`.
    /// @param importer The file with the import, as it was given or found: its links count. Without a file
    ///                 name, as at the prompt, it is a folder, and an empty path is the current one.
    /// @return The module, or why there is none.
    [[nodiscard]] virtual std::expected<LoadedModule, ImportError> load(
        std::string_view moduleName, std::filesystem::path const& importer) = 0;

    /// @param path The path of a file.
    /// @return The one path by which that file is told apart from others.
    [[nodiscard]] virtual std::filesystem::path canonical(std::filesystem::path const& path) const = 0;

    /// Lists what an import could name, for completion.
    /// @param folder The part in front of the last dot, as `Tools` for `import Tools.`; empty if there is
    /// none.
    /// @param importer The same as for load().
    /// @return The modules and folders in there, without that part, sorted; each once. Empty if the source
    ///         cannot tell.
    [[nodiscard]] virtual std::vector<std::string> namesIn(std::string_view /*folder*/,
                                                           std::filesystem::path const& /*importer*/)
    {
        return {};
    }

    /// Forgets what it remembers of the files, so that load() finds what has changed. A source that asks
    /// another one passes this on.
    virtual void forgetFiles() = 0;
};

/// Finds modules in a file system. It remembers what is in a folder until forgetFiles() is called; Checker
/// does that for each program.
class FileModuleSource final: public ModuleSource
{
  public:
    /// @param fs The file system; must outlive this object.
    /// @param searchPaths The folders to look in, in this order. They need not exist.
    FileModuleSource(core::platform::FileSystem const& fs, std::vector<std::filesystem::path> searchPaths);

    [[nodiscard]] std::expected<LoadedModule, ImportError> load(
        std::string_view moduleName, std::filesystem::path const& importer) override;
    [[nodiscard]] std::filesystem::path canonical(std::filesystem::path const& path) const override;

    [[nodiscard]] std::vector<std::string> namesIn(std::string_view folder,
                                                   std::filesystem::path const& importer) override;

    void forgetFiles() override { _listings.clear(); }

  private:
    /// A folder to look in.
    struct Base
    {
        std::filesystem::path folder; ///< The folder.
        ModulePlace place {};         ///< What it is for the importing file.
    };

    /// The names in a folder.
    struct Names
    {
        std::set<std::string, std::less<>> exact; ///< As they are stored.
        /// Those beyond ASCII, from the composed form to the stored one.
        std::map<std::string, std::string, std::less<>> composed;
    };

    /// The names in a folder, or why it cannot be read.
    using Listing = std::expected<Names, std::string>;

    [[nodiscard]] std::vector<Base> basesFor(std::filesystem::path const& importer) const;
    [[nodiscard]] Listing const& listingOf(std::filesystem::path const& folder);
    [[nodiscard]] std::expected<std::optional<std::filesystem::path>, ImportError> look(
        std::filesystem::path const& folder, std::filesystem::path const& file);
    [[nodiscard]] std::vector<std::filesystem::path> otherSpellings(std::filesystem::path const& folder,
                                                                    std::filesystem::path const& file);
    [[nodiscard]] ImportError missing(std::string_view moduleName,
                                      std::vector<Base> const& bases,
                                      std::filesystem::path const& file);

    core::platform::FileSystem const& _fs;
    std::vector<std::filesystem::path> _searchPaths;
    std::map<std::filesystem::path, Listing> _listings;
};

// }}}

} // namespace endo::frontend
