// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <format>
#include <optional>
#include <ranges>
#include <set>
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
            _file { input.file },
            _imported { input.imported },
            _held { input.file,
                    input.imported,
                    [](typedtree::Type const& type) {
                        return std::holds_alternative<typedtree::ResultType>(type);
                    } },
            _reports { reports }
        {
        }

        void found(syntax::Stmt const& statement, syntax::Let const& let)
        {
            for (auto const& binding: let.bindings)
            {
                // To take apart what the program still has loses nothing.
                if (!binding.parameters.empty() || (takesApart(*binding.target) && isKept(*binding.body)))
                    continue;
                look(*binding.target, { .let = statement.id, .visibility = let.visibility, .whole = {} });
            }
        }

        /// Functions at the top level number their names from 0 again, so a name can replace another one.
        void found(syntax::Pattern const& pattern, syntax::NamePattern const& /*node*/)
        {
            auto const* const local = targetOf<LocalRef>(pattern.id);
            if (local != nullptr && !_letNames.contains(pattern.id))
                _locals.erase(local->local);
        }

        /// To write to a variable is not to look at it.
        void found(syntax::Expr const& /*expr*/, syntax::Binary const& node)
        {
            if (node.op == syntax::BinaryOp::Assign)
                _written.insert(node.left->id);
        }

        void found(syntax::Expr const& expr, syntax::Name const& /*node*/) { use(expr.id); }

        void found(syntax::Expr const& expr, syntax::Field const& /*node*/) { use(expr.id); }

        /// Reports what was lost. Call it at the end, when all uses are known.
        void finish()
        {
            for (auto const& [binding, definition]: _topLevel)
                if (_usedAtTopLevel.contains(binding))
                    _definitions[definition].isUsed = true;
            for (auto const& part: _parts)
                if (!isUsed(part.definition))
                    std::visit([&](auto const& node) { report(*part.pattern, node); }, part.pattern->node);
        }

      private:
        /// Where in a `let` a pattern stands.
        struct Position
        {
            syntax::NodeId let {}; ///< The statement.
            syntax::Visibility visibility {};
            std::optional<std::size_t> whole; ///< The definition of the innermost `as` around it.
        };

        /// A name that a `let` defines.
        struct Definition
        {
            syntax::NodeId let {};            ///< The statement.
            std::optional<std::size_t> whole; ///< The definition that names a value with this one in it.
            bool isUsed = false;
        };

        /// A pattern that can lose a result: a name, `_`, or a record pattern with `_` for the other fields.
        struct Part
        {
            syntax::Pattern const* pattern = nullptr;
            std::optional<std::size_t> definition; ///< Of the name, or of the innermost `as` around it.
        };

        /// @return Whether a pattern looks at parts of the value, and does not only name or drop the whole.
        [[nodiscard]] static bool takesApart(syntax::Pattern const& pattern)
        {
            auto const* plain = &pattern;
            while (auto const* const named = std::get_if<syntax::AsPattern>(&plain->node))
                plain = named->pattern.get();
            return !std::holds_alternative<syntax::NamePattern>(plain->node)
                   && !std::holds_alternative<syntax::WildcardPattern>(plain->node);
        }

        /// @return Whether an expression only names a value, or a field or element of one, so that the value
        /// is
        ///         still there afterwards. A property makes a new value each time.
        [[nodiscard]] bool isKept(syntax::Expr const& expr) const
        {
            auto const* source = &expr;
            while (true)
            {
                if (isProperty(source->id) || _file.members.contains(source->id))
                    return false;
                if (auto const* const paren = std::get_if<syntax::Paren>(&source->node))
                    source = paren->inner.get();
                else if (auto const* const index = std::get_if<syntax::Index>(&source->node))
                    source = index->base.get();
                else if (auto const* const field = std::get_if<syntax::Field>(&source->node);
                         field != nullptr && !_file.resolved.targets.contains(source->id))
                    source = field->base.get();
                else // `M.x` is a name too.
                    return field != nullptr || std::holds_alternative<syntax::Name>(source->node);
            }
        }

        [[nodiscard]] bool isProperty(syntax::NodeId node) const
        {
            if (auto const* const top = targetOf<TopLevelRef>(node))
                return _file.resolved.bindings[std::to_underlying(top->binding)].kind == BindingKind::Getter;
            auto const* const import = targetOf<ImportRef>(node);
            if (import == nullptr)
                return false;
            return std::ranges::any_of(_imported | std::views::values, [&](auto const& module) {
                auto const value = module->values.find(import->name);
                return module->name == import->module && value != module->values.end()
                       && value->second.kind != ValueKind::Value;
            });
        }

        /// Looks at a pattern and what is inside.
        void look(syntax::Pattern const& pattern, Position position)
        {
            if (auto const* const named = std::get_if<syntax::AsPattern>(&pattern.node))
            {
                // The patterns inside take the same value, so the name itself loses nothing more.
                position.whole = define(*named->name, position);
                look(*named->pattern, position);
                return;
            }
            if (std::holds_alternative<syntax::NamePattern>(pattern.node))
            {
                auto const known = _definitions.size();
                auto const definition = define(pattern, position);
                // Alternatives define a name several times.
                if (definition == known)
                    _parts.push_back({ .pattern = &pattern, .definition = definition });
                return;
            }
            auto const* const record = std::get_if<syntax::RecordPattern>(&pattern.node);
            if (std::holds_alternative<syntax::WildcardPattern>(pattern.node)
                || (record != nullptr && record->others == syntax::OtherFields::Ignored))
                _parts.push_back({ .pattern = &pattern, .definition = position.whole });
            syntax::forEachChild(pattern, [&](auto const& child) {
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Pattern>)
                    look(child, position);
            });
        }

        /// @return The index of the definition of a name.
        std::size_t define(syntax::Pattern const& name, Position const& position)
        {
            _letNames.insert(name.id);
            auto const* const local = targetOf<LocalRef>(name.id);
            auto const* const top = targetOf<TopLevelRef>(name.id);
            if (local != nullptr)
                if (auto const known = _locals.find(local->local);
                    known != _locals.end() && _definitions[known->second].let == position.let)
                    return known->second;

            auto const index = _definitions.size();
            // What other files can use counts as used.
            _definitions.push_back({ .let = position.let,
                                     .whole = position.whole,
                                     .isUsed = top != nullptr && !isOwn(position.visibility) });
            if (local != nullptr)
                _locals.insert_or_assign(local->local, index);
            else if (top != nullptr)
                _topLevel.emplace(top->binding, index);
            return index;
        }

        /// @return Whether a name or one for a value around it is used.
        [[nodiscard]] bool isUsed(std::optional<std::size_t> definition) const
        {
            while (definition && !_definitions[*definition].isUsed)
                definition = _definitions[*definition].whole;
            return definition.has_value();
        }

        /// @return Whether only this file can use a name of the top level.
        [[nodiscard]] bool isOwn(syntax::Visibility visibility) const
        {
            return visibility == syntax::Visibility::Private
                   || (visibility == syntax::Visibility::Plain
                       && _file.resolved.kind == typedtree::FileKind::Script);
        }

        void use(syntax::NodeId node)
        {
            if (_written.contains(node))
                return;
            if (auto const* const local = targetOf<LocalRef>(node))
            {
                if (auto const known = _locals.find(local->local); known != _locals.end())
                    _definitions[known->second].isUsed = true;
            }
            else if (auto const* const top = targetOf<TopLevelRef>(node))
            {
                // A function can use a name that is defined further down.
                _usedAtTopLevel.insert(top->binding);
            }
        }

        void report(syntax::Pattern const& pattern, syntax::NamePattern const& name)
        {
            if (holdsResult(pattern))
                _reports.error(pattern.range,
                               std::format("'{}' holds a result that is never looked at", name.name),
                               std::string { Hint });
        }

        void report(syntax::Pattern const& pattern, syntax::WildcardPattern const& /*node*/)
        {
            if (holdsResult(pattern))
                _reports.error(pattern.range, "this result is not used", std::string { Hint });
        }

        void report(syntax::Pattern const& pattern, syntax::RecordPattern const& record)
        {
            auto const type = _file.typeOf.find(pattern.id);
            if (type == _file.typeOf.end())
                return;
            auto const named =
                record.fields
                | std::views::transform([](auto const& field) { return std::string_view { field.name }; })
                | std::ranges::to<std::set>();
            if (auto const field = _held.otherFieldHolding(type->second, named))
                _reports.error(pattern.range,
                               std::format("'_' drops the field '{}', which holds a result", *field),
                               std::string { Hint });
        }

        /// The others lose nothing themselves.
        template <typename Node>
        void report(syntax::Pattern const& /*pattern*/, Node const& /*node*/)
        {
        }

        [[nodiscard]] bool holdsResult(syntax::Pattern const& pattern)
        {
            auto const type = _file.typeOf.find(pattern.id);
            return type != _file.typeOf.end() && _held.holds(type->second);
        }

        /// @return What a node refers to, if it is of a certain kind.
        template <typename Ref>
        [[nodiscard]] Ref const* targetOf(syntax::NodeId node) const
        {
            auto const target = _file.resolved.targets.find(node);
            return target == _file.resolved.targets.end() ? nullptr : std::get_if<Ref>(&target->second);
        }

        TypedFile const& _file;
        ModuleExports const& _imported;
        HeldTypes _held;
        Reports& _reports;
        std::vector<Definition> _definitions;
        std::vector<Part> _parts;
        /// The indices of the definitions that can be used at the current place.
        std::unordered_map<typedtree::LocalId, std::size_t> _locals;
        std::unordered_map<typedtree::BindingId, std::size_t> _topLevel; ///< Those of the top level.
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
