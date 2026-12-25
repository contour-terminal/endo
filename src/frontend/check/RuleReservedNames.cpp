// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <string_view>

#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>

namespace endo::frontend
{

namespace
{
    /// What a name is given to.
    enum class Named : uint8_t
    {
        Type,  ///< A type.
        Value, ///< A value, a function, a parameter or a property. A field is none of them: it stays free.
    };

    /// A name that gets a meaning of its own later.
    struct ReservedName
    {
        std::string_view name; ///< The name.
        Named named;           ///< What it cannot be given to.
    };

    constexpr auto ReservedNames = std::to_array<ReservedName>({
        { .name = "crosses", .named = Named::Type },
        { .name = "ieee32", .named = Named::Type },
        { .name = "ieee64", .named = Named::Type },
        { .name = "lent", .named = Named::Type },
        { .name = "own", .named = Named::Type },
        { .name = "extern", .named = Named::Value },
        { .name = "ieee32", .named = Named::Value },
        { .name = "ieee64", .named = Named::Value },
        { .name = "tryF32", .named = Named::Value },
        { .name = "tryF64", .named = Named::Value },
        { .name = "tryIeee32", .named = Named::Value },
        { .name = "tryIeee64", .named = Named::Value },
        { .name = "unsafe", .named = Named::Value },
    });

    /// Finds the declarations of reserved names.
    class ReservedNameWalk: public RuleWalk
    {
      public:
        explicit ReservedNameWalk(Reports& reports): _reports { reports } {}

        void found(syntax::Pattern const& pattern, syntax::NamePattern const& node)
        {
            check(pattern.range, node.name, Named::Value);
        }

        void found(syntax::Stmt const& /*statement*/, syntax::PropertyDecl const& node)
        {
            check(node.name.range, node.name.name, Named::Value);
        }

        void found(syntax::Stmt const& /*statement*/, syntax::TypeDecl const& node)
        {
            check(node.name.range, node.name.name, Named::Type);
        }

      private:
        void check(SourceRange const& range, std::string_view name, Named named)
        {
            if (std::ranges::any_of(ReservedNames, [&](ReservedName const& each) {
                    return each.named == named && each.name == name;
                }))
                _reports.error(range,
                               std::format("'{}' is reserved for a later version of the language", name),
                               "choose another name");
        }

        Reports& _reports;
    };
} // namespace

void checkReservedNames(RuleInput const& input, Reports& reports)
{
    auto walk = ReservedNameWalk { reports };
    walk.visitAll(input.file.resolved.file);
}

} // namespace endo::frontend
