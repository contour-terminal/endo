// SPDX-License-Identifier: Apache-2.0
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/HeldTypes.hpp>
#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>
#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend
{

namespace
{
    constexpr auto Hint = std::string_view { "handle its 'Error' with 'match' or '?', or write ignore (…)" };

    /// Finds results that a `let` takes and nobody looks at.
    class LostResults: public RuleWalk
    {
      public:
        LostResults(RuleInput const& input, Reports& reports):
            _file { input.file }, _held { input.file, input.imported, isResult }, _reports { reports }
        {
        }

        void found(syntax::Stmt const& statement, syntax::Let const& let)
        {
            for (auto const& binding: let.bindings)
            {
                if (!binding.parameters.empty())
                    continue;
                checkWildcards(*binding.target);
                syntax::forEachName(*binding.target, [&](syntax::Pattern const& name) {
                    define(name, statement.id, let.visibility);
                });
            }
        }

        /// Functions at the top level number their names from 0 again, so a name can replace another one.
        void found(syntax::Pattern const& pattern, syntax::NamePattern const& /*node*/)
        {
            auto const* const local = targetOf<LocalRef>(pattern.id);
            if (local != nullptr && !_letNames.contains(pattern.id))
                forget(local->local);
        }

        /// To write to a variable is not to look at it.
        void found(syntax::Expr const& /*expr*/, syntax::Binary const& node)
        {
            if (node.op == syntax::BinaryOp::Assign)
                _written.insert(node.left->id);
        }

        void found(syntax::Expr const& expr, syntax::Name const& /*node*/) { use(expr.id); }

        void found(syntax::Expr const& expr, syntax::Field const& /*node*/) { use(expr.id); }

        /// Reports the names that were not used. Call it at the end.
        void finish()
        {
            for (auto const& unused: _locals | std::views::values)
                report(unused);
            for (auto const& [binding, name]: _topLevel)
                if (!_usedAtTopLevel.contains(binding))
                    report({ .name = name, .let = {} });
        }

      private:
        /// A name that was not used so far.
        struct Unused
        {
            syntax::Pattern const* name = nullptr; ///< The NamePattern.
            syntax::NodeId let {};                 ///< The statement that defines it.
        };

        [[nodiscard]] static bool isResult(typedtree::Type const& type)
        {
            return std::holds_alternative<typedtree::ResultType>(type);
        }

        void define(syntax::Pattern const& name, syntax::NodeId let, syntax::Visibility visibility)
        {
            _letNames.insert(name.id);
            if (auto const* const local = targetOf<LocalRef>(name.id))
            {
                // Alternatives of a pattern define a name several times.
                auto const known = _locals.find(local->local);
                if (known != _locals.end() && known->second.let == let)
                    return;
                forget(local->local);
                _locals.emplace(local->local, Unused { .name = &name, .let = let });
            }
            else if (auto const* const top = targetOf<TopLevelRef>(name.id);
                     top != nullptr && isOwn(visibility))
            {
                _topLevel.emplace_back(top->binding, &name);
            }
        }

        /// @return Whether only this file can use a name of the top level.
        [[nodiscard]] bool isOwn(syntax::Visibility visibility) const
        {
            return visibility == syntax::Visibility::Private
                   || (visibility == syntax::Visibility::Plain
                       && _file.resolved.kind == typedtree::FileKind::Script);
        }

        /// Ends the search for uses of a name.
        void forget(typedtree::LocalId local)
        {
            if (auto const known = _locals.extract(local))
                report(known.mapped());
        }

        void use(syntax::NodeId node)
        {
            if (_written.contains(node))
                return;
            if (auto const* const local = targetOf<LocalRef>(node))
                _locals.erase(local->local);
            else if (auto const* const top = targetOf<TopLevelRef>(node))
                _usedAtTopLevel.insert(top->binding);
        }

        void report(Unused const& unused)
        {
            auto const type = _file.typeOf.find(unused.name->id);
            if (type != _file.typeOf.end() && _held.holds(type->second))
                _reports.error(unused.name->range,
                               std::format("'{}' holds a result that is never looked at",
                                           std::get<syntax::NamePattern>(unused.name->node).name),
                               std::string { Hint });
        }

        void checkWildcards(syntax::Pattern const& pattern)
        {
            if (std::holds_alternative<syntax::WildcardPattern>(pattern.node))
            {
                auto const* const type = typeOfNode(_file, pattern.id);
                if (type != nullptr && isResult(*type))
                    _reports.error(pattern.range, "this result is not used", std::string { Hint });
                return;
            }
            syntax::forEachChild(pattern, [&](auto const& child) {
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Pattern>)
                    checkWildcards(child);
            });
        }

        /// @return What a node refers to, if it is of a certain kind.
        template <typename Ref>
        [[nodiscard]] Ref const* targetOf(syntax::NodeId node) const
        {
            auto const target = _file.resolved.targets.find(node);
            return target == _file.resolved.targets.end() ? nullptr : std::get_if<Ref>(&target->second);
        }

        TypedFile const& _file;
        HeldTypes _held;
        Reports& _reports;
        std::unordered_map<typedtree::LocalId, Unused> _locals;
        std::vector<std::pair<typedtree::BindingId, syntax::Pattern const*>> _topLevel;
        std::unordered_set<typedtree::BindingId> _usedAtTopLevel;
        std::unordered_set<syntax::NodeId> _letNames; ///< The patterns that a `let` defines.
        std::unordered_set<syntax::NodeId> _written;  ///< The names in front of a `<-`.
    };
} // namespace

void checkLostResults(RuleInput const& input, Reports& reports)
{
    auto rule = LostResults { input, reports };
    rule.visitAll(input.file.resolved.file);
    rule.finish();
}

} // namespace endo::frontend
