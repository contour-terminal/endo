// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <span>
#include <string_view>
#include <variant>

#include <frontend/Diagnostic.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/NameTable.hpp>
#include <frontend/syntax/LostNames.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

/// Calls a function with the text of each name that a `let` or a property defines, if a statement is one.
template <typename Visit>
void forEachDefinedName(syntax::Stmt const& statement, Visit const& visit)
{
    if (auto const* const let = std::get_if<syntax::Let>(&statement.node))
    {
        for (auto const& binding: let->bindings)
            if (binding.purpose == syntax::BindingPurpose::Program)
                syntax::forEachName(*binding.target, [&](syntax::Pattern const& pattern) {
                    visit(std::string_view { std::get<syntax::NamePattern>(pattern.node).name });
                });
    }
    else if (auto const* const property = std::get_if<syntax::PropertyDecl>(&statement.node))
        visit(std::string_view { property->name.name });
}

/// @param module An inline module.
/// @return Its statements; none if it has an error.
[[nodiscard]] std::span<syntax::StmtPtr const> statementsOf(syntax::ModuleDecl const& module);

/// Adds the names that are visible in the whole file: its types with their cases, its inline modules and what
/// it imports. The functions and values are only counted, as names that are defined further down.
/// @param statements The statements of the file. The names point into them.
/// @param imported What it imports.
/// @param names Receives the names.
/// @param diagnostics Receives an error for each type or module that is defined twice.
void addFileNames(std::span<syntax::StmtPtr const> statements,
                  ModuleExports const& imported,
                  NameTable& names,
                  Diagnostics& diagnostics);

/// Adds the types of a file, and the names that it would define without its errors, to an interface.
/// @param statements The statements of the file.
/// @param interface Receives them.
void addTypesTo(std::span<syntax::StmtPtr const> statements, ModuleInterface& interface);

} // namespace endo::frontend
