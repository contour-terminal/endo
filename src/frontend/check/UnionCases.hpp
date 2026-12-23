// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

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
    /// @param file The file; its own unions and those of the language are known.
    /// @param catalogue The other built-in unions.
    UnionCases(ResolvedFile const& file, Catalogue const& catalogue);

    /// @param type A union, as a pattern refers to it.
    /// @return Its cases in the order of their declaration; none if it is not known.
    [[nodiscard]] std::span<UnionCase const> find(TypeRef const& type) const;

  private:
    std::map<TypeRef, std::vector<UnionCase>> _cases;
};

} // namespace endo::frontend
