// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <variant>

#include <frontend/check/HeldTypes.hpp>
#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>

namespace endo::frontend
{

namespace
{
    /// Where a `let` stands.
    enum class LetPlace : uint8_t
    {
        Block,  ///< Where a `let use` can stand too.
        Module, ///< At the top level of a module.
    };

    constexpr auto InFunction = std::string_view { "open it in a function" };

    /// Finds values that must be closed and that nothing closes.
    class ClosedValues: public RuleWalk
    {
      public:
        ClosedValues(RuleInput const& input, Reports& reports):
            _input { input },
            _held { input.file,
                    input.imported,
                    [&file = input.file](typedtree::Type const& type) { return mustBeClosed(file, type); } },
            _reports { reports }
        {
        }

        void found(syntax::Stmt const& statement, syntax::Let const& let)
        {
            if (let.kind != syntax::LetKind::Plain && let.kind != syntax::LetKind::Mutable)
                return;
            for (auto const& binding: let.bindings)
                if (binding.parameters.empty())
                    check(*binding.target,
                          _topLevelOfModule.contains(statement.id) ? LetPlace::Module : LetPlace::Block);
        }

        /// Reports every `let use` at the top level of a module and of the modules in it. Nothing would close
        /// such a value, since a module does not end.
        void checkTopLevel(std::span<syntax::StmtPtr const> statements)
        {
            for (auto const& statement: statements)
            {
                if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
                {
                    if (auto const* const block = std::get_if<syntax::Block>(&module->body->node))
                        checkTopLevel(block->statements);
                    continue;
                }
                auto const* const let = std::get_if<syntax::Let>(&statement->node);
                if (let == nullptr)
                    continue;
                _topLevelOfModule.insert(statement->id);
                if (let->kind == syntax::LetKind::Use)
                    _reports.error(let->bindings.front().target->range,
                                   "'let use' cannot stand at the top level of a module",
                                   std::string { InFunction });
            }
        }

        void found(syntax::Expr const& expr, syntax::Name const& /*node*/)
        {
            auto const target = _input.file.resolved.targets.find(expr.id);
            if (target != _input.file.resolved.targets.end())
                checkRef(expr, target->second);
        }

        void found(syntax::Expr const& expr, syntax::Field const& /*node*/)
        {
            if (auto const member = _input.file.members.find(expr.id); member != _input.file.members.end())
                checkRef(expr, member->second.function);
        }

      private:
        /// Checks what a use of the function `ref` is given.
        void checkRef(syntax::Expr const& expr, Target const& function)
        {
            auto const* const builtin = std::get_if<BuiltinRef>(&function);
            if (builtin == nullptr || builtin->name != "ref")
                return;
            auto const arguments = _input.file.typeArguments.find(expr.id);
            if (arguments != _input.file.typeArguments.end()
                && std::ranges::any_of(arguments->second,
                                       [&](typedtree::TypeId type) { return _held.holds(type); }))
                _reports.error(expr.range,
                               "a 'ref' cannot hold a value that must be closed",
                               "keep in it what you read from the value, not the value itself");
        }

        /// Checks the names in a pattern, and `_`, which loses the value.
        /// @param place Where the `let` stands; this chooses the hint.
        void check(syntax::Pattern const& pattern, LetPlace place)
        {
            auto const* const type = typeOfNode(_input.file, pattern.id);
            if (type != nullptr && mustBeClosed(_input.file, *type))
            {
                if (_input.ownership != nullptr && _input.ownership->ends.names.contains(pattern.id))
                    return; // It is closed at the end of its name.
                _reports.error(pattern.range,
                               "this value must be closed",
                               place == LetPlace::Module
                                   ? std::string { InFunction }
                                   : "write 'let use', or 'let manual' if something else closes it");
                return;
            }
            if (namesWhole(pattern))
            {
                auto const whole = _input.file.typeOf.find(pattern.id);
                if (whole != _input.file.typeOf.end() && _held.holds(whole->second))
                    _reports.error(pattern.range,
                                   "this value holds one that must be closed",
                                   place == LetPlace::Module
                                       ? std::string { InFunction }
                                       : "take it apart with 'match': an arm closes what it names");
                return;
            }
            syntax::forEachChild(pattern, [&](auto const& child) {
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Pattern>)
                    check(child, place);
            });
        }

        /// @return Whether a pattern does not take a value apart, or gives it a name before that.
        [[nodiscard]] static bool namesWhole(syntax::Pattern const& pattern)
        {
            return std::holds_alternative<syntax::NamePattern>(pattern.node)
                   || std::holds_alternative<syntax::WildcardPattern>(pattern.node)
                   || std::holds_alternative<syntax::AsPattern>(pattern.node);
        }

        RuleInput const& _input;
        HeldTypes _held;
        std::unordered_set<syntax::NodeId> _topLevelOfModule; ///< Each `let` there.
        Reports& _reports;
    };
} // namespace

void checkClosedValues(RuleInput const& input, Reports& reports)
{
    auto rule = ClosedValues { input, reports };
    if (input.file.resolved.kind == typedtree::FileKind::Module)
        rule.checkTopLevel(input.file.resolved.file.statements);
    rule.visitAll(input.file.resolved.file);
}

} // namespace endo::frontend
