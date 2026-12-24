// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <frontend/syntax/Syntax.hpp>
#include <typedtree/Tree.hpp>

/// @file EffectPlaces.hpp
/// Where a file can declare effects.

namespace endo::frontend
{

/// Who can use a definition.
enum class Reach : uint8_t
{
    File,     ///< Only the file itself. It need not declare its effects.
    Exported, ///< Other files.
};

/// A `let` with one name, or the `get` or `set` of a property.
struct EffectDefinition
{
    syntax::Binding const* binding {}; ///< The definition. Its target is a NamePattern.
    std::string name;                  ///< Its name.
    std::string path;        ///< The same with the inline modules in front, as in TypedFile::exports.
    Reach reach {};          ///< Who can use it.
    uint32_t column = 1;     ///< Where its first line starts.
    syntax::LetKind kind {}; ///< With which `let` it is defined.
};

/// A parameter and where it can be used.
struct EffectParameter
{
    std::string name;               ///< Its name.
    syntax::NodeId pattern {};      ///< Its NamePattern.
    SourceRange scope;              ///< The function.
    syntax::TypeExpr const* type;   ///< Its type; null if not written.
    syntax::Clauses const* clauses; ///< Those of the function.
};

/// A function type in the source.
struct WrittenFunctionType
{
    syntax::FunctionType const* type {}; ///< The type.
    bool isResult = false;               ///< Whether it is the type of a result, where a `uses` would belong
                                         ///< to the function if it had no parentheses.
    std::string field;                   ///< The field of a record whose whole type it is; else empty.
};

/// A name that a pattern of an exported `let` defines beside others.
struct ExportedPart
{
    std::string name;          ///< The name.
    std::string path;          ///< See EffectDefinition::path.
    syntax::NodeId pattern {}; ///< Its NamePattern.
    SourceRange range;         ///< Where it stands.
};

/// All places of a file that have to do with declared effects. It refers to the file.
class EffectPlaces
{
  public:
    /// @param file The file; must outlive this object.
    /// @param kind What kind of file it is. Only modules export something.
    EffectPlaces(syntax::File const& file, typedtree::FileKind kind);

    /// @return The definitions in the order of the source, local ones too.
    [[nodiscard]] std::span<EffectDefinition const> definitions() const noexcept { return _definitions; }

    /// @return What other files can use of a `let (a, b) = …` without a type.
    [[nodiscard]] std::span<ExportedPart const> parts() const noexcept { return _parts; }

    /// @return Every `uses`, except that of the file.
    [[nodiscard]] std::span<syntax::EffectList const* const> lists() const noexcept { return _lists; }

    /// @return The name of a definition; empty if there is none.
    [[nodiscard]] std::string_view nameOf(syntax::NodeId definition) const;

    /// @return The function type with a range; null if there is none.
    [[nodiscard]] WrittenFunctionType const* functionTypeAt(SourceRange const& range) const;

    /// @return The name that is all of an expression, as in `Tools.load`; empty if it is no name.
    [[nodiscard]] std::string nameAt(SourceRange const& range) const;

    /// @param name The name of a parameter.
    /// @param place Where it is used.
    /// @return The innermost parameter of that name; null if there is none.
    [[nodiscard]] EffectParameter const* parameterAt(std::string_view name, SourceRange const& place) const;

    /// @return All parameters. An outer function stands in front of those in it.
    [[nodiscard]] std::span<EffectParameter const> parameters() const noexcept { return _parameters; }

  private:
    enum class Level : uint8_t
    {
        Local,
        Top,
    };

    void visit(syntax::Stmt const& statement, Level level, std::string const& prefix);
    void visitAll(std::span<syntax::StmtPtr const> statements, std::string const& prefix);
    void add(syntax::Binding const& binding,
             std::string const& path,
             Reach reach,
             uint32_t column,
             syntax::LetKind kind);
    void addParameters(std::span<syntax::Parameter const> parameters,
                       syntax::Clauses const& clauses,
                       SourceRange const& scope);
    void addResult(syntax::TypeExpr const* type);
    void addFields(syntax::TypeDecl const& declaration);

    template <typename Part>
    void visitBelow(Part const& part);
    template <typename Node>
    void look(Node const& node);

    typedtree::FileKind _kind {};
    std::vector<EffectDefinition> _definitions;
    std::vector<ExportedPart> _parts;
    std::vector<syntax::EffectList const*> _lists;
    std::unordered_map<syntax::NodeId, std::string> _names;
    std::unordered_set<syntax::NodeId> _results;             ///< The types of results.
    std::unordered_map<syntax::NodeId, std::string> _fields; ///< The names of fields, by their types.
    std::map<SourceRange, WrittenFunctionType> _functionTypes;
    std::vector<EffectParameter> _parameters;
    std::vector<syntax::Expr const*> _usedNames; ///< The expressions that are only a name.
};

} // namespace endo::frontend
