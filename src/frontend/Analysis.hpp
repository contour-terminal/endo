// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/KeptModules.hpp>
#include <frontend/SourcePosition.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/ImportGraph.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/Scheme.hpp>
#include <frontend/check/Target.hpp>
#include <frontend/syntax/Syntax.hpp>

/// What the tools know about a source text: the language server, the formatter, completion and the prompt.
///
/// **Incomplete source.** There is always a result, also while something is being typed. The parser stops at
/// the first mistake in a statement of the file or of an inline module and goes on at the next one, so what
/// is known about all other statements stays, and in the broken one what stands in front of the mistake. What
/// is not known is missing: a name without a symbol, an expression without a type.
///
/// **Positions** are those of the diagnostics. Lines and columns count from 1. A column is one Unicode code
/// point: neither a byte, nor a UTF-16 unit as in the language server protocol, nor a cell of the terminal.
/// So a tab is one column, an emoji that is made of several code points is several, and a byte that is no
/// UTF-8 is one. A line ends with LF or CRLF, and neither has a column. A byte order mark at the start of the
/// text has none either.
namespace endo::frontend
{

/// A node of the syntax tree. The pointers are never null.
using NodeRef =
    std::variant<syntax::Stmt const*, syntax::Expr const*, syntax::Pattern const*, syntax::TypeExpr const*>;

/// What a symbol is.
enum class SymbolKind : uint8_t
{
    Local,     ///< A parameter, or a name that is defined inside of a function or block.
    Value,     ///< A value at the top level of a file or of an inline module.
    Function,  ///< The same with parameters.
    Property,  ///< Something with a `get`, a `set` or both.
    Type,      ///< A type; also as the function that converts to it, `Port x` or `tryPort x`.
    Case,      ///< A case of a union.
    Field,     ///< A field of a record.
    Module,    ///< A module: a file, an inline one, or one with built-in functions such as `Option`.
    Condition, ///< `self`, `result`, or a parameter of a function type, which only conditions can use.
};

/// Where something is defined.
struct DefinitionPlace
{
    std::filesystem::path file; ///< The file, see Analysis::path() and ImportedModule::path.
    SourceRange range;          ///< Its name there; for a file as a module the start of the file.
};

/// Something with a name that the source defines or uses. What the source only imports is not there.
struct Symbol
{
    std::string name;             ///< Its last part, as in `trim`.
    SymbolKind kind {};           ///< What it is.
    std::optional<Target> target; ///< What the names refer to; none for a field or module.
    std::optional<TypeRef> owner; ///< For a field the record that has it, for a case the union.
    /// Where it is defined: in this file or in an imported one. Nothing for what is built in.
    std::optional<DefinitionPlace> definition;
    /// Where its plain name means it, unless another definition hides it: for a local, value, function or
    /// property of this file. It reaches up to the next thing that does not see it, so a place behind
    /// unfinished source counts, both as inside of the last definition and as behind it.
    std::optional<SourceRange> visibleIn;
    std::vector<SourceRange> uses; ///< Every use in this file, in the order of their places.
};

/// What a name does at its place.
enum class NameRole : uint8_t
{
    Use,        ///< It refers to something, also in an assignment.
    Definition, ///< It is defined there. In `A x | B x` both `x` do that for one symbol.
};

/// A name in the source, without the modules in front of it, which are names of their own.
struct NameAt
{
    SourceRange range;                  ///< Where it stands; never over several lines.
    NameRole role {};                   ///< What it does there.
    Symbol const* symbol {};            ///< What it stands for; never null. It belongs to the Analysis.
    std::optional<syntax::NodeId> node; ///< The expression, pattern or type that is this name, if one is.
};

struct AnalysedFile;

/// The result of Analyzer::analyze(). It can be moved, and pointers into it stay valid then.
class Analysis
{
  public:
    Analysis(Analysis const&) = delete;
    Analysis(Analysis&&) noexcept;
    Analysis& operator=(Analysis const&) = delete;
    Analysis& operator=(Analysis&&) noexcept;
    ~Analysis();

    /// @return The path that was given to Analyzer::analyze().
    [[nodiscard]] std::filesystem::path const& path() const noexcept;

    /// @return Its text, with the ways to count places in it.
    [[nodiscard]] SourceLines const& lines() const noexcept;

    /// @return The errors and warnings in this file, in the order in which the steps report them; a note
    ///         belongs to the one in front of it. The errors of an imported module are in modules(), but not
    ///         those of the rules and of patterns.
    [[nodiscard]] std::span<Diagnostic const> diagnostics() const noexcept;

    /// @return The syntax tree. File::comments has all comments.
    [[nodiscard]] syntax::File const& tree() const noexcept;

    /// @return The file with its targets and types, for what the functions below do not offer.
    [[nodiscard]] TypedFile const& typed() const noexcept;

    /// @return The modules that it imports, directly or not, with their paths, sources, trees and comments.
    [[nodiscard]] ImportGraph const& modules() const noexcept;

    /// @return What the modules offer that this file imports, by their names in this file.
    [[nodiscard]] ModuleExports const& imported() const noexcept;

    /// @param name The name of a module in the whole program, as in an ImportRef.
    /// @return What it offers, also if this file does not import it itself; null if there is none.
    [[nodiscard]] ModuleInterface const* moduleNamed(std::string_view name) const;

    /// Finds the nodes around a place. A node is around it if it has the character behind the place. If there
    /// is none, the node that ends there counts, so there is one for a cursor behind the last character.
    /// @param position The place. One that the source does not have is allowed.
    /// @return The nodes, the outermost first, each a part of the one before it; none between statements.
    [[nodiscard]] std::vector<NodeRef> nodesAt(SourcePosition position) const;

    /// Finds the name at a place, by the same rule as nodesAt(). Where one word is two names, as the bare
    /// field in `{ x }`, it is the variable and not the field.
    /// @param position The place.
    /// @return The name, or null if there is none or nothing is known about it.
    [[nodiscard]] NameAt const* nameAt(SourcePosition position) const;

    /// @return All names that something is known about, in the order of their places.
    [[nodiscard]] std::span<NameAt const> names() const noexcept;

    /// @return All symbols, in the order in which their names first appear.
    [[nodiscard]] std::span<Symbol const> symbols() const noexcept;

    /// @param node An expression or pattern.
    /// @return Its type at that place: for a use of something generic with the types that the variables stand
    ///         for. Its own variables are called as in the type of the definition at the top level around it,
    ///         and their limits are not there. Nothing if it is not known.
    [[nodiscard]] std::optional<Scheme> typeOf(syntax::NodeId node) const;

    /// @param symbol A symbol of this analysis.
    /// @return Its type as it was defined, with its variables and their limits; for toString(). For a field
    /// it
    ///         is that of a function from the record to the field. Nothing for a type, module or condition,
    ///         and if it is not known.
    [[nodiscard]] std::optional<Scheme> typeOf(Symbol const& symbol) const;

  private:
    friend class Analyzer;
    struct Data;

    explicit Analysis(std::unique_ptr<Data const> data) noexcept;

    std::unique_ptr<Data const> _data;
};

/// Reads and checks sources for a tool, up to and including the rules. They are not lowered, so what only the
/// lowering reports, which is that something is not supported yet, is not there.
///
/// It lives as long as the tool and keeps the modules that the sources import. A module is read again only
/// after filesChanged(), and checked again only if its text, its name in the program or something that it
/// imports is different then. One thread at a time can use it.
class Analyzer
{
  public:
    /// @param catalogue The built-in functions and types; must outlive this object and all results.
    /// @param modules Finds the modules; must outlive this object.
    Analyzer(Catalogue const& catalogue, ModuleSource& modules);
    ~Analyzer() = default;
    Analyzer(Analyzer const&) = delete;
    Analyzer(Analyzer&&) = delete;
    Analyzer& operator=(Analyzer const&) = delete;
    Analyzer& operator=(Analyzer&&) = delete;

    /// Analyses a source.
    ///
    /// Earlier lines of a prompt will come as one more parameter at the end that can be left out. What they
    /// define needs nothing new in the result: it is a Symbol whose definition is in another file, the
    /// earlier entry, just as that of an imported name.
    /// @param path The path of the file, which also tells what kind of file it is, see fileKindOf(). It need
    ///             not exist. Imports are looked for from there.
    /// @param source Its text, which can be newer than the file.
    /// @return What is known about the source. It does not need this object any more.
    [[nodiscard]] Analysis analyze(std::filesystem::path path, std::string source);

    /// @return The names that an import can have, see ModuleSource::namesIn().
    [[nodiscard]] std::vector<std::string> modulesIn(std::string_view folder,
                                                     std::filesystem::path const& importer)
    {
        return _modules.namesIn(folder, importer);
    }

    /// Says that any files and folders can have changed.
    void filesChanged() { _modules.filesChanged(); }

    /// Says that some files have changed, see KeptModules::filesChanged().
    /// @param paths The files and folders that are new, different or gone.
    void filesChanged(std::span<std::filesystem::path const> paths) { _modules.filesChanged(paths); }

    /// Says that the text of a file has changed, as while it is written in an editor.
    /// @param path The file, see KeptModules::textChanged().
    void textChanged(std::filesystem::path const& path) { _modules.textChanged(path); }

    /// @return How many times a module was checked, without the sources that were analysed.
    [[nodiscard]] std::size_t checkedModules() const noexcept { return _checkedModules; }

  private:
    /// A module that has been checked.
    struct CheckedModule
    {
        std::string name;                                 ///< Its name in the program.
        std::string source;                               ///< Its text.
        std::vector<Diagnostic> loading;                  ///< What was reported before it was checked.
        ModuleExports imported;                           ///< What it imports.
        Diagnostics diagnostics;                          ///< All that was reported.
        std::shared_ptr<ModuleInterface const> interface; ///< What other files can know about it.
    };

    [[nodiscard]] std::shared_ptr<ModuleInterface const> check(ImportedModule& module,
                                                               ModuleExports imported);
    [[nodiscard]] AnalysedFile check(std::filesystem::path path,
                                     std::string source,
                                     Diagnostics& diagnostics);

    Catalogue const& _catalogue;
    KeptModules _modules;
    std::map<std::filesystem::path, CheckedModule> _checked; ///< The last form of each module, by its path.
    std::size_t _checkedModules = 0;
};

} // namespace endo::frontend
