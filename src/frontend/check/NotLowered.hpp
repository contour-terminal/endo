// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string_view>
#include <tuple>
#include <type_traits>

#include <frontend/syntax/Syntax.hpp>

/// What the lowering does not handle yet. It is an error to use it, so that no tree is ever wrong.
namespace endo::frontend
{

/// A kind of syntax node without lowering.
template <typename Node>
struct NotLoweredNode
{
    std::string_view name; ///< What it is called in the message.
};

/// Every kind of node that is not handled yet. To support one, remove it here and write its overload in
/// Lowerer.
inline constexpr auto NotLoweredNodes = std::tuple {
    // Expressions
    NotLoweredNode<syntax::Comprehension> { "comprehensions" },
    NotLoweredNode<syntax::Record> { "records" },
    NotLoweredNode<syntax::Update> { "copies of records" },
    NotLoweredNode<syntax::Match> { "'match'" },
    NotLoweredNode<syntax::TryWith> { "'try' with 'with'" },
    NotLoweredNode<syntax::TryFinally> { "'finally'" },
    NotLoweredNode<syntax::Lazy> { "'lazy'" },
    NotLoweredNode<syntax::Seq> { "'seq'" },
    NotLoweredNode<syntax::CommandExpr> { "commands" },
    // Statements
    NotLoweredNode<syntax::PropertyDecl> { "properties" },
    NotLoweredNode<syntax::ImportStmt> { "'import'" },
    NotLoweredNode<syntax::Yield> { "'yield'" },
    // Definitions of types
    NotLoweredNode<syntax::RecordDecl> { "record types" },
    NotLoweredNode<syntax::UnionDecl> { "union types" },
    // Patterns
    NotLoweredNode<syntax::LiteralPattern> { "literals in patterns" },
    NotLoweredNode<syntax::ConstructorPattern> { "cases in patterns" },
    NotLoweredNode<syntax::ListPattern> { "lists in patterns" },
    NotLoweredNode<syntax::ConsPattern> { "'::' in patterns" },
    NotLoweredNode<syntax::RecordPattern> { "records in patterns" },
    NotLoweredNode<syntax::OrPattern> { "'|' in patterns" },
    NotLoweredNode<syntax::AsPattern> { "'as' in patterns" },
};

/// What else is not handled yet: one use of something that is handled otherwise.
namespace not_lowered
{
    inline constexpr auto Imports = std::string_view { "names of other modules" };
    inline constexpr auto Cases = std::string_view { "cases of unions, options and results" };
    inline constexpr auto CaseTests = std::string_view { "'.isSome' and the like" };
    inline constexpr auto Fields = std::string_view { "fields of records" };
    inline constexpr auto OptionalFields = std::string_view { "'?.'" };
    inline constexpr auto Propagation = std::string_view { "'?'" };
    inline constexpr auto Default = std::string_view { "'?|'" };
    inline constexpr auto TryToMake = std::string_view { "'try' in front of the name of a type" };
    inline constexpr auto Use = std::string_view { "'let use'" };
    inline constexpr auto RecursiveValues = std::string_view { "'let rec' of a value that is no 'fun'" };
    inline constexpr auto BuiltinTypes = std::string_view { "this built-in type" };
    /// These two are limits that stay.
    inline constexpr auto LargePatterns = std::string_view { "a 'let' that takes apart more than 64 names" };
    inline constexpr auto Copies =
        std::string_view { "copies of a generic function inside a function for so many types" };
} // namespace not_lowered

namespace detail
{
    template <typename Node, typename... Rows>
    [[nodiscard]] consteval std::string_view notLoweredName(std::tuple<Rows...> const& rows)
    {
        auto name = std::string_view {};
        auto const look = [&]<typename Row>(NotLoweredNode<Row> const& row) {
            if constexpr (std::is_same_v<Row, Node>)
                name = row.name;
        };
        std::apply([&](auto const&... row) { (look(row), ...); }, rows);
        return name;
    }
} // namespace detail

/// The name of a kind of node in the message; empty if it is handled.
template <typename Node>
inline constexpr auto NotLoweredName = detail::notLoweredName<Node>(NotLoweredNodes);

/// A kind of node that is not handled yet.
template <typename Node>
concept NotLowered = !NotLoweredName<Node>.empty();

} // namespace endo::frontend
