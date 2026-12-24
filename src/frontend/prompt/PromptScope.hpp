// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/NameLookup.hpp>
#include <frontend/check/NameTable.hpp>
#include <frontend/check/Resolver.hpp>
#include <frontend/check/Scheme.hpp>
#include <frontend/prompt/PromptTypes.hpp>
#include <frontend/syntax/PromptLine.hpp>
#include <frontend/syntax/WordScope.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

/// A name from an earlier command, `init.endo` or a directory config.
struct VisibleName
{
    std::string name; ///< The name.
    NameKind kind {}; ///< Value, Case, Type or Module.
    std::string type; ///< As text; empty for modules and types.
    Layer layer {};   ///< Where it was defined.
};

/// What a tree holds on to after it has run, so that it cannot be released.
///
/// What only its `main` used does not count, since that has run. What counts are the uses in functions,
/// lambdas, `lazy`, `seq` and closing functions, and the functions that are used as values.
struct SessionUses
{
    /// What of other sessions it holds on to for good: a value can have it, and nobody knows where that is.
    std::set<ReleasedDefinition> imports;
    /// The same for its own exported names, and those that are a `let use`.
    std::set<std::string, std::less<>> kept;
    /// What its functions use while they run, by their exported names. When a function is released, nothing
    /// can call it any more, so it does not hold on to this either.
    std::map<std::string, std::set<ReleasedDefinition>, std::less<>> byFunction;
    /// Whether it has a command that can change the names in scope, or uses a function that has one.
    syntax::NameChange nameChange {};
};

/// @param tree The tree of a session.
/// @return What it holds on to.
[[nodiscard]] SessionUses usesOf(typedtree::Tree const& tree);

/// The names that a part brings into scope without defining them.
struct BroughtNames
{
    /// What an `import` could load, by the name in its line.
    ModuleExports imports;
    std::vector<std::string> failedImports;  ///< The names in the lines of the others.
    std::shared_ptr<NameTable const> opened; ///< What `open` makes visible; null if there is no `open`.
    /// The names of those imported modules that can change the names in scope when a function runs.
    std::set<std::string, std::less<>> nameChangers;

    /// @return Whether it opens a module of which nothing is known.
    [[nodiscard]] bool opensUnknown() const;

    /// @return The first parts of the names, which nothing stands for if the part does not run.
    [[nodiscard]] std::vector<std::string> names() const;
};

/// What the names of the interfaces start with that a line should have defined, but whose command did not
/// run. No tree has such a name.
inline constexpr auto NotRunPrefix = std::string_view { "session:not-run-" };

/// @param module The name of a module or session in the whole program.
/// @return Whether it stands for definitions that did not run. Their use is an error.
[[nodiscard]] constexpr bool didNotRun(std::string_view module) noexcept
{
    return module.starts_with(NotRunPrefix);
}

/// Why a name is not defined although a definition of it was typed.
enum class UndefinedReason : uint8_t
{
    Mistake,     ///< The definition has a mistake.
    LineMistake, ///< Something else in its line has one.
    Failure,     ///< It ran and failed, or was stopped.
    FileMistake, ///< The session file that defines it has a mistake, maybe somewhere else.
    InitStopped, ///< `init.endo` has stopped before it, or at it.
    FileStopped, ///< Another file has.
};

/// @return What an interface defines, also types, cases and modules.
[[nodiscard]] std::vector<std::string> definedNamesOf(ModuleInterface const& interface);

/// The names that a typed line sees.
class PromptScope final: public syntax::WordScope
{
  public:
    /// @param catalogue The built-in functions and types; must outlive this object.
    explicit PromptScope(Catalogue const& catalogue);

    [[nodiscard]] syntax::WordMeaning meaningOf(std::string_view name) const override;
    [[nodiscard]] std::string commandOf(std::string_view name) const override;

    /// A definition of the library is no other one: an alias that has failed must not become the program.
    [[nodiscard]] std::string_view whyUndefined(std::string_view name) const override;

    /// @return The names in scope, sorted, without those of the library.
    [[nodiscard]] std::vector<VisibleName> names() const;

    /// @param name    A name of any kind.
    /// @param besides The layer that does not count, if there is one.
    /// @return Whether the library or the session has defined the name, also if something hides it.
    [[nodiscard]] bool isDefined(std::string_view name, std::optional<Layer> besides) const;

    /// Adds what a session defines.
    /// @param session What it exports. Its types always count.
    /// @param counted The names that count, as ModuleInterface::values has them, such as `x:2`.
    /// @param uses What its tree holds on to.
    /// @param layer Where its names belong.
    /// @param brought What it imports and opens. Its own definitions hide what it opens, as in a file.
    /// @return What can be released now.
    [[nodiscard]] std::vector<ReleasedDefinition> define(
        std::shared_ptr<ModuleInterface const> const& session,
        std::span<std::string const> counted,
        SessionUses uses,
        Layer layer,
        BroughtNames const& brought = {});

    /// Notes names that a line should have defined, but did not. As long as nothing else defines them, their
    /// use is an error, and no program of such a name runs.
    /// @param names The names.
    /// @param reason Why they are not defined.
    /// @param layer Where they would belong.
    /// @param file The name of the session file that has the mistake; empty for a typed line.
    void noteUndefined(std::span<std::string const> names,
                       UndefinedReason reason,
                       Layer layer,
                       std::string_view file = {});

    /// Takes the names of a layer out of scope. What they hid is visible again.
    /// @param layer The layer.
    /// @return What can be released now.
    [[nodiscard]] std::vector<ReleasedDefinition> close(Layer layer);

    /// @return The visible names, with their targets.
    [[nodiscard]] NameTable const& table() const noexcept { return _table; }

    /// @param file A file that was resolved with table().
    /// @return The sessions and modules that it uses, by their names in the whole program.
    [[nodiscard]] ModuleExports exportsFor(ResolvedFile const& file) const;

    /// @param name A name of the environment.
    /// @return Whether a `let export` of it did not run, so that `$NAME` must not give an older value.
    [[nodiscard]] bool isMissing(std::string_view name) const;

    /// @param tree The tree of a part.
    /// @return Whether it uses something of an earlier command that can change the names in scope, as `f ()`
    ///         behind `let f () = & cd a`.
    [[nodiscard]] syntax::NameChange nameChangeOf(typedtree::Tree const& tree) const;

    /// The types that a line can use, also without their names: `{ x = 1 }` finds a record by its fields.
    struct ShownTypes
    {
        std::set<TypeName> names; ///< The types in scope, also those in modules.
        ModuleExports records;    ///< The sessions that define the records among them.
    };

    /// @return The types in scope, without those that did not run.
    [[nodiscard]] ShownTypes shownTypes() const;

  private:
    /// One meaning of a name.
    struct Meaning
    {
        NameEntry entry; ///< What it is.
        /// The session or module that defines it; without a name if the library does. Never null.
        std::shared_ptr<ModuleInterface const> origin;
        std::size_t order {}; ///< When it came. Meanings that came together do not hide each other.
        Layer layer {};
        /// Of a module the name by which it can be used, such as `Tools.Text`; else empty.
        std::string modulePath;
        /// The values of sessions that can be used by this meaning: itself, or those of the module.
        std::vector<ReleasedDefinition> exports;
    };

    /// Meanings that come together.
    struct Arrival
    {
        std::size_t order {}; ///< See Meaning::order.
        Layer layer {};       ///< Where they belong.
    };

    [[nodiscard]] static bool hides(Meaning const& newer, Meaning const& older);
    [[nodiscard]] static bool isHidden(std::vector<Meaning> const& meanings, std::size_t index);
    [[nodiscard]] static std::vector<Meaning const*> visibleOf(std::vector<Meaning> const& meanings);
    [[nodiscard]] syntax::WordKind kindInLibrary(NameEntry const& entry) const;
    [[nodiscard]] syntax::WordKind kindOfSession(std::string_view head, NameEntry const& entry) const;
    [[nodiscard]] std::shared_ptr<ModuleInterface const> originOf(
        NameEntry const& entry, std::shared_ptr<ModuleInterface const> const& session) const;
    void import(ModuleExports const& imports, Arrival arrival);
    void open(NameTable const& opened,
              std::shared_ptr<ModuleInterface const> const& session,
              Arrival arrival);
    void add(std::string const& name,
             NameEntry entry,
             std::shared_ptr<ModuleInterface const> origin,
             std::string modulePath,
             Arrival arrival);
    void tidy();
    [[nodiscard]] std::expected<NameEntry, LookupResult> find(std::string_view name) const;
    [[nodiscard]] ModuleValue const* valueOf(std::string_view name, NameEntry const& entry) const;
    void show(std::string const& name);
    [[nodiscard]] static NameEntry joinedModule(std::string const& name,
                                                std::span<Meaning const* const> modules);
    void drop(Meaning const& meaning);
    void dropDefinition(ReleasedDefinition definition);
    [[nodiscard]] std::vector<ReleasedDefinition> releaseUnused();

    Catalogue const& _catalogue;
    NameTable _library; ///< The names of the catalogue.
    NameTable _table;
    /// The meanings of each name that can be visible now or when a layer is closed, the newest last.
    std::map<std::string, std::vector<Meaning>, std::less<>> _meanings;
    std::set<std::string, std::less<>> _changed;      ///< The names with new meanings, up to the next tidy().
    std::size_t _lastOrder = 0;                       ///< The highest Meaning::order.
    std::map<ReleasedDefinition, std::size_t> _named; ///< How many meanings each value has.
    /// What values can hold on to. It never gets smaller: which of them are still there is not known.
    std::set<ReleasedDefinition> _used;
    /// What each function uses that is not released.
    std::map<ReleasedDefinition, std::set<ReleasedDefinition>> _usedByFunction;
    /// The definitions without a name that something still uses.
    std::set<ReleasedDefinition> _nameless;
    bool _hasDropped = false; ///< Whether something was added to these since the last release.

    /// A name that is not defined although a definition of it was typed.
    struct Undefined
    {
        std::string why; ///< See whyUndefined().
        Layer layer {};
    };

    std::map<std::string, Undefined, std::less<>> _undefined;
    /// The sessions and modules that can change the names in scope.
    std::set<std::string, std::less<>> _nameChangers;
};

} // namespace endo::frontend
