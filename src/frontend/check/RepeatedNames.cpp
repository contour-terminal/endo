// SPDX-License-Identifier: Apache-2.0
#include <cstddef>
#include <format>
#include <iterator>
#include <memory>
#include <ranges>
#include <set>
#include <span>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

#include <frontend/check/RepeatedNames.hpp>

namespace endo::frontend
{

namespace
{
    /// Reports the repeated names in one group: the parameters of a function, or a pattern.
    class NameGroup
    {
      public:
        /// @param diagnostics Receives the errors.
        explicit NameGroup(Diagnostics& diagnostics): _diagnostics { diagnostics } {}

        /// Adds the names of a pattern.
        void add(syntax::Pattern const& pattern)
        {
            if (auto const* const name = std::get_if<syntax::NamePattern>(&pattern.node))
                add(name->name, pattern.range);
            else if (auto const* const choice = std::get_if<syntax::OrPattern>(&pattern.node))
                add(*choice);
            else
                syntax::forEachChild(pattern, [&](auto const& child) {
                    if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Pattern>)
                        add(child);
                });
        }

      private:
        void add(std::string_view name, SourceRange const& range)
        {
            if (_seen.insert(name).second)
                _names.push_back(name);
            else
                _diagnostics.error(range,
                                   std::format("the name '{}' is given twice", name),
                                   "write another name, or '_' for a value that is not needed");
        }

        /// Only one alternative applies, so none of them sees the names of the others.
        void add(syntax::OrPattern const& choice)
        {
            auto const outside = static_cast<std::ptrdiff_t>(_names.size());
            auto inside = std::vector<std::string_view> {};
            for (auto const& alternative: choice.alternatives)
            {
                add(*alternative);
                auto const added = std::next(_names.begin(), outside);
                for (auto const name: std::ranges::subrange(added, _names.end()))
                {
                    _seen.erase(name);
                    inside.push_back(name);
                }
                _names.erase(added, _names.end());
            }
            for (auto const name: inside)
                if (_seen.insert(name).second)
                    _names.push_back(name);
        }

        Diagnostics& _diagnostics;
        std::set<std::string_view> _seen;
        std::vector<std::string_view> _names; ///< What is in `_seen`, in the order in which it was added.
    };

    /// Looks for the parameters and patterns in a part of a program and below it.
    class RepeatedNameFinder
    {
      public:
        /// @param diagnostics Receives the errors.
        explicit RepeatedNameFinder(Diagnostics& diagnostics): _diagnostics { diagnostics } {}

        void operator()(syntax::Pattern const& pattern) const { NameGroup { _diagnostics }.add(pattern); }

        void operator()(syntax::TypeExpr const& type) const { syntax::forEachChild(type, *this); }

        void operator()(syntax::Expr const& expr) const
        {
            auto const* const lambda = std::get_if<syntax::Lambda>(&expr.node);
            if (lambda == nullptr)
            {
                syntax::forEachChild(expr, *this);
                return;
            }
            checkParameters(lambda->parameters);
            check(lambda->type);
            check(lambda->body);
        }

        void operator()(syntax::Stmt const& statement) const
        {
            if (auto const* const let = std::get_if<syntax::Let>(&statement.node))
                for (auto const& binding: let->bindings)
                    check(binding);
            else if (auto const* const property = std::get_if<syntax::PropertyDecl>(&statement.node))
                for (auto const& accessor: property->accessors)
                    check(accessor.function);
            else
                syntax::forEachChild(statement, *this);
        }

      private:
        template <typename Node>
        void check(std::unique_ptr<Node> const& node) const
        {
            if (node)
                (*this)(*node);
        }

        void check(syntax::Binding const& binding) const
        {
            check(binding.target);
            checkParameters(binding.parameters);
            check(binding.type);
            syntax::forEachChild(binding.clauses, *this);
            check(binding.body);
        }

        void checkParameters(std::vector<syntax::Parameter> const& parameters) const
        {
            auto group = NameGroup { _diagnostics };
            for (auto const& parameter: parameters)
            {
                group.add(*parameter.pattern);
                check(parameter.type);
            }
        }

        Diagnostics& _diagnostics;
    };
} // namespace

void reportRepeatedNames(std::span<syntax::StmtPtr const> statements, Diagnostics& diagnostics)
{
    auto const find = RepeatedNameFinder { diagnostics };
    for (auto const& statement: statements)
        find(*statement);
}

} // namespace endo::frontend
