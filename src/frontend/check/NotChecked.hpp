// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

/// What is missing at a place.
enum class NotCheckedKind : uint8_t
{
    Unverified,   ///< Nothing checks what is written there. The file can have a tree all the same.
    NotSupported, ///< It has no form in the tree yet, so the file has no tree.
};

/// NotChecked::what for a statement at the top level of a module.
inline constexpr auto ModuleTopLevel = std::string_view { "module top level" };

/// A place that the front end reads but does not check yet.
struct NotChecked
{
    SourceRange range; ///< The place; for a `where` that of its condition.
    /// What stands there: the word of a clause, as `requires` or `uses`, or `where`, `assert`, `assume`,
    /// `module top level`, or a text that starts with NotLoweredPrefix.
    std::string what;
    NotCheckedKind kind {}; ///< What is missing.

    bool operator==(NotChecked const&) const = default;
};

/// Lists every clause, list of effects, `where`, `assert` and `assume` of a file, and the statements at the
/// top level of a module that are no definitions. A command is no entry, as it states nothing that could be
/// checked.
/// @param file The file. It can have errors.
/// @param kind What kind of file it is.
/// @return The places in their order.
[[nodiscard]] std::vector<NotChecked> findNotChecked(syntax::File const& file, typedtree::FileKind kind);

/// @param file The file. It can have errors.
/// @return Every `let manual` with all that belongs to it, in their order.
[[nodiscard]] std::vector<SourceRange> findManualResources(syntax::File const& file);

} // namespace endo::frontend
