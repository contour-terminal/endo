// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string_view>
#include <tuple>
#include <type_traits>

#include <frontend/syntax/Syntax.hpp>

/// What the type inference does not handle yet. It is an error to use it, so that nothing passes silently.
namespace endo::frontend
{

/// A kind of syntax node without inference.
template <typename Node>
struct NotSupportedNode
{
    std::string_view name; ///< What it is called in the message.
};

/// Every kind of node that is not handled yet. To support one, remove it here and write its `visit`.
inline constexpr auto NotSupportedNodes = std::tuple {
    // Expressions
    NotSupportedNode<syntax::ValueParameter> { "value parameters" },
    NotSupportedNode<syntax::Comprehension> { "comprehensions" },
    NotSupportedNode<syntax::Record> { "records" },
    NotSupportedNode<syntax::Update> { "records" },
    NotSupportedNode<syntax::Match> { "'match'" },
    NotSupportedNode<syntax::TryWith> { "'try'" },
    NotSupportedNode<syntax::TryFinally> { "'try'" },
    NotSupportedNode<syntax::Lazy> { "'lazy'" },
    NotSupportedNode<syntax::Seq> { "'seq'" },
    NotSupportedNode<syntax::CommandExpr> { "commands" },
    // Patterns
    NotSupportedNode<syntax::ConstructorPattern> { "patterns for cases" },
    NotSupportedNode<syntax::ListPattern> { "patterns for lists" },
    NotSupportedNode<syntax::ConsPattern> { "patterns for lists" },
    NotSupportedNode<syntax::RecordPattern> { "patterns for records" },
    NotSupportedNode<syntax::OrPattern> { "patterns with '|'" },
    NotSupportedNode<syntax::AsPattern> { "patterns with 'as'" },
    // Statements
    NotSupportedNode<syntax::TypeDecl> { "type declarations" },
    NotSupportedNode<syntax::PropertyDecl> { "properties" },
    NotSupportedNode<syntax::Yield> { "'yield'" },
    // Types
    NotSupportedNode<syntax::ValueArgument> { "values as type arguments" },
};

/// What else is not handled yet: one use of something that is handled otherwise.
namespace not_supported
{
    inline constexpr auto Fields = std::string_view { "fields" };
    inline constexpr auto OptionalFields = std::string_view { "'?.'" };
    inline constexpr auto Propagate = std::string_view { "'?'" };
    inline constexpr auto Default = std::string_view { "'?|'" };
    inline constexpr auto LetUse = std::string_view { "'let use' and 'let manual'" };
    inline constexpr auto Imports = std::string_view { "names of other modules" };
    inline constexpr auto OwnTypes = std::string_view { "values of declared types" };
} // namespace not_supported

namespace detail
{
    template <typename Node, typename... Rows>
    [[nodiscard]] consteval std::string_view notSupportedName(std::tuple<Rows...> const& rows)
    {
        auto name = std::string_view {};
        auto const look = [&]<typename Row>(NotSupportedNode<Row> const& row) {
            if constexpr (std::is_same_v<Row, Node>)
                name = row.name;
        };
        std::apply([&](auto const&... row) { (look(row), ...); }, rows);
        return name;
    }
} // namespace detail

/// The name of a kind of node in the message; empty if it is handled.
template <typename Node>
inline constexpr auto NotSupportedName = detail::notSupportedName<Node>(NotSupportedNodes);

/// A kind of node that is not handled yet.
template <typename Node>
concept NotSupported = !NotSupportedName<Node>.empty();

} // namespace endo::frontend
