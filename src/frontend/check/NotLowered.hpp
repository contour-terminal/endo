// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string_view>
#include <tuple>
#include <type_traits>

#include <frontend/syntax/Syntax.hpp>

/// What the lowering does not handle yet. It is an error to use it, so that no tree is ever wrong.
namespace endo::frontend
{

/// What the message for such a construct starts with. All other messages of the lowering are errors of the
/// program.
inline constexpr auto NotLoweredPrefix = std::string_view { "not supported yet: " };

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
    NotLoweredNode<syntax::Lazy> { "'lazy'" },
    NotLoweredNode<syntax::Seq> { "'seq'" },
    NotLoweredNode<syntax::CommandExpr> { "commands" },
    // Statements
    NotLoweredNode<syntax::PropertyDecl> { "properties" },
    NotLoweredNode<syntax::Yield> { "'yield'" },
};

/// What else is not handled yet: one use of something that is handled otherwise.
namespace not_lowered
{
    inline constexpr auto TryToMake = std::string_view { "'try' in front of the name of a type" };
    /// The tree names what the file itself closes by its number at the top level.
    inline constexpr auto UnnamedUse = std::string_view { "'let use' without a name at the top level" };
    inline constexpr auto ModuleUse = std::string_view { "'let use' at the top level of a module" };
    inline constexpr auto RecursiveValues = std::string_view { "'let rec' of a value that is no 'fun'" };
    inline constexpr auto BuiltinTypes = std::string_view { "this built-in type" };
    /// These are limits that stay.
    inline constexpr auto LargeTypes = std::string_view { "a type that is made of so many others" };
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
