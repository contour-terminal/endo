// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

/// A place that the front end reads but does not check yet.
struct NotChecked
{
    SourceRange range; ///< The place; for a `where` that of its condition.
    /// What stands there: the word of a clause, as `requires` or `uses`, or `where`, `assert`, `assume`,
    /// `command`, `module top level`, or a text that starts with NotLoweredPrefix.
    std::string what;

    bool operator==(NotChecked const&) const = default;
};

/// Lists every clause, list of effects, `where`, `assert`, `assume` and command of a file, and the statements
/// at the top level of a module that are no definitions.
/// @param file The file. It can have errors.
/// @param kind What kind of file it is.
/// @return The places in their order.
[[nodiscard]] std::vector<NotChecked> findNotChecked(syntax::File const& file, typedtree::FileKind kind);

/// @param file The file. It can have errors.
/// @return Every `let manual` with all that belongs to it, in their order.
[[nodiscard]] std::vector<SourceRange> findManualResources(syntax::File const& file);

} // namespace endo::frontend
