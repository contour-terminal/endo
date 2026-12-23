// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/check/Modules.hpp>
#include <frontend/check/Resolver.hpp>
#include <frontend/check/Target.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

/// Whether a case of a union holds something.
enum class CaseContent : uint8_t
{
    Nothing, ///< As `None`.
    Value,   ///< As `Some x`; several parts are one tuple.
};

/// A case of a union.
struct UnionCase
{
    std::string name;       ///< Its name.
    CaseContent content {}; ///< Whether it holds something.
    /// The name with as much in front as it takes to mean this case, however little is opened: `Geo.Dot`, or
    /// `Shape.Dot` if several types have a `Dot`. Empty if there is no such name.
    std::string clearName;
    /// Whether another type in its file has a case of this name.
    bool isShared = false;
};

/// Calls a function with each type declaration in a file, also those in its inline modules.
/// @param statements The statements at the top level.
/// @param visit Takes the name, `Inner.T` for a type in an inline module, and the syntax::TypeDecl.
/// @param prefix The names of the modules around the statements, with a dot behind each.
template <typename Visit>
void forEachType(std::span<syntax::StmtPtr const> statements,
                 Visit const& visit,
                 std::string const& prefix = {})
{
    for (auto const& statement: statements)
    {
        if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node))
            visit(prefix + type->name.name, *type);
        else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
            if (auto const* const block = std::get_if<syntax::Block>(&module->body->node))
                forEachType(block->statements, visit, prefix + module->name.name + ".");
    }
}

/// Knows the cases of the unions that a file can use.
class UnionCases
{
  public:
    /// Knows the unions of a file, those of the modules that it imports, and the built-in ones.
    /// @param file The file.
    /// @param catalogue The built-in types, without those of the language.
    /// @param imported The modules. One that only they import does not matter: no pattern can name its cases.
    UnionCases(ResolvedFile const& file, Catalogue const& catalogue, ModuleExports const& imported);

    /// @param type A union, as a pattern refers to it.
    /// @return Its cases in the order of their declaration; none if it is not known.
    [[nodiscard]] std::span<UnionCase const> find(TypeRef const& type) const;

  private:
    /// The unions of one file, in the order of their declaration.
    using Unions = std::vector<std::pair<TypeRef, std::vector<UnionCase>>>;

    /// Finds the clear names of the cases in one file.
    /// @param path What stands in front of every name of the file.
    void add(Unions unions, std::string_view path);

    std::map<TypeRef, std::vector<UnionCase>> _unions;
    std::set<std::string, std::less<>> _names; ///< The names of all cases in the program.
};

} // namespace endo::frontend
