// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <iterator>
#include <map>
#include <ranges>
#include <utility>

#include "ValidatorParts.hpp"

namespace endo::typedtree::validation
{

namespace
{
    /// A local bound by a pattern, with the position of its first binding.
    struct Bound
    {
        TypeId type {};
        std::size_t position {};
    };

    using BoundLocals = std::map<LocalId, Bound>;

    /// @return Whether two alternatives bind the same locals with the same types.
    bool bindsSame(BoundLocals const& a, BoundLocals const& b)
    {
        return std::ranges::equal(a, b, [](auto const& first, auto const& second) {
            return first.first == second.first && first.second.type == second.second.type;
        });
    }

    class PatternChecker
    {
      public:
        PatternChecker(Facts& facts, std::span<Generic const> generics, ExprId where):
            _facts { facts }, _generics { generics }, _where { where }
        {
        }

        std::vector<PatternLocal> check(PatternId root, TypeId matched)
        {
            // Every pattern is visited before its children, so going back through the visits sees all
            // children before their parent.
            auto visits = std::vector<PatternId> {};
            auto pending = std::vector<Expected> {
                {
                    .id = root,
                    .type = { .type = matched, .arguments = std::nullopt },
                },
            };
            while (!pending.empty())
            {
                auto const next = pending.back();
                pending.pop_back();
                visits.push_back(next.id);
                auto const children = checkOne(next);
                std::ranges::copy(children | std::views::reverse, std::back_inserter(pending));
            }

            auto bound = std::map<PatternId, BoundLocals> {};
            for (auto const position:
                 std::views::iota(std::size_t { 0 }, visits.size()) | std::views::reverse)
                bound[visits[position]] = boundBy(visits[position], position, bound);

            auto locals = std::vector<std::pair<LocalId, Bound>>(bound[root].begin(), bound[root].end());
            std::ranges::sort(locals, {}, [](auto const& local) { return local.second.position; });
            auto result = std::vector<PatternLocal> {};
            for (auto const& [local, binding]: locals)
                result.push_back({ .local = local, .type = binding.type });
            return result;
        }

      private:
        /// A pattern still to be checked. A pattern below a wrong one is only expected to have its own type.
        struct Expected
        {
            PatternId id {};
            Instance type;
        };

        void report(std::string message) { _facts.report(_where, std::move(message)); }

        /// Checks a pattern by itself.
        /// @return Its children, with the types they must have.
        std::vector<Expected> checkOne(Expected const& expected)
        {
            auto const& pattern = _facts.tree().pattern(expected.id);
            auto const name = std::format("pattern {}", nodeInfo(pattern.kind).name);
            checkMentionedType(_facts, pattern.type, name, _generics, _where);
            _facts.expectType(pattern.type, expected.type, name, _where);

            auto const types =
                std::visit([&](auto const& kind) { return childTypes(kind, pattern, name); }, pattern.kind);
            auto children = std::vector<Expected> {};
            for (auto const index: std::views::iota(std::size_t { 0 }, pattern.children.size()))
            {
                auto const child = pattern.children[index];
                auto const ownType =
                    Instance { .type = _facts.tree().pattern(child).type, .arguments = std::nullopt };
                auto const type = index < types.size() ? types[index] : std::nullopt;
                children.push_back({ .id = child, .type = type.value_or(ownType) });
            }
            return children;
        }

        /// The types that the children of a pattern must have; empty where that cannot be said.
        using ChildTypes = std::vector<std::optional<Instance>>;

        static Instance exactly(TypeId type) { return { .type = type, .arguments = std::nullopt }; }

        ChildTypes childTypes(WildcardPattern const& /*kind*/,
                              Pattern const& /*pattern*/,
                              std::string const& /*name*/)
        {
            return {};
        }

        ChildTypes childTypes(BindPattern const& /*kind*/,
                              Pattern const& /*pattern*/,
                              std::string const& /*name*/)
        {
            return {};
        }

        ChildTypes childTypes(LiteralPattern const& kind, Pattern const& pattern, std::string const& name)
        {
            std::visit([&](auto const& literal) { checkLiteral(literal, pattern.type, name); }, kind.value);
            return {};
        }

        ChildTypes childTypes(TuplePattern const& /*kind*/, Pattern const& pattern, std::string const& name)
        {
            auto const* const tuple = _facts.as<TupleType>(pattern.type);
            if (!tuple)
                return wrongKind(pattern, "a tuple", name);
            if (!expectCount(pattern, tuple->elements.size(), name))
                return {};
            auto types = ChildTypes {};
            std::ranges::transform(tuple->elements, std::back_inserter(types), exactly);
            return types;
        }

        ChildTypes childTypes(ListPattern const& /*kind*/, Pattern const& pattern, std::string const& name)
        {
            auto const* const list = _facts.as<ListType>(pattern.type);
            if (!list)
                return wrongKind(pattern, "a list", name);
            return ChildTypes(pattern.children.size(), exactly(list->element));
        }

        ChildTypes childTypes(ConsPattern const& /*kind*/, Pattern const& pattern, std::string const& name)
        {
            auto const* const list = _facts.as<ListType>(pattern.type);
            if (!list)
                return wrongKind(pattern, "a list", name);
            return { exactly(list->element), exactly(pattern.type) };
        }

        ChildTypes childTypes(RecordPattern const& kind, Pattern const& pattern, std::string const& name)
        {
            if (!_facts.recordFields(pattern.type))
                return wrongKind(pattern, "a record", name);
            return _facts.fieldTypes(pattern.type, kind.fields, _where);
        }

        ChildTypes childTypes(CasePattern const& kind, Pattern const& pattern, std::string const& name)
        {
            auto const fields = _facts.caseFields(pattern.type, kind.name);
            if (!fields)
            {
                report(std::format("type {} has no case '{}'", _facts.describe(pattern.type), kind.name));
                return {};
            }
            if (!expectCount(pattern, fields->fields.size(), name))
                return {};
            auto types = ChildTypes {};
            for (auto const& field: fields->fields)
                types.emplace_back(Instance { .type = field.type, .arguments = fields->arguments });
            return types;
        }

        ChildTypes childTypes(OrPattern const& /*kind*/, Pattern const& pattern, std::string const& /*name*/)
        {
            return ChildTypes(pattern.children.size(), exactly(pattern.type));
        }

        ChildTypes childTypes(AsPattern const& /*kind*/, Pattern const& pattern, std::string const& /*name*/)
        {
            return { exactly(pattern.type) };
        }

        ChildTypes wrongKind(Pattern const& pattern, std::string_view expected, std::string const& name)
        {
            _facts.reportKind(pattern.type, expected, name, _where);
            return {};
        }

        bool expectCount(Pattern const& pattern, std::size_t expected, std::string const& name)
        {
            if (pattern.children.size() != expected)
                report(std::format("{} has {}, expected {}",
                                   name,
                                   counted(pattern.children.size(), "child", "children"),
                                   expected));
            return pattern.children.size() == expected;
        }

        void checkLiteral(StringExpr const& /*literal*/, TypeId type, std::string const& name)
        {
            _facts.expectType(type, Primitive::Str, name, _where);
        }

        void checkLiteral(BoolExpr const& /*literal*/, TypeId type, std::string const& name)
        {
            _facts.expectType(type, Primitive::Bool, name, _where);
        }

        void checkLiteral(UnitExpr const& /*literal*/, TypeId type, std::string const& name)
        {
            _facts.expectType(type, Primitive::Unit, name, _where);
        }

        void checkLiteral(auto const& number, TypeId type, std::string const& name)
        {
            _facts.checkLiteral(number, type, name, _where);
        }

        /// Collects the locals that a pattern binds, taking those of its children out of `bound`.
        BoundLocals boundBy(PatternId id, std::size_t position, std::map<PatternId, BoundLocals>& bound)
        {
            auto const& pattern = _facts.tree().pattern(id);
            auto locals = BoundLocals {};
            if (std::holds_alternative<OrPattern>(pattern.kind))
            {
                locals = std::move(bound[pattern.children.front()]);
                for (auto const index: std::views::iota(std::size_t { 1 }, pattern.children.size()))
                    if (!bindsSame(locals, bound[pattern.children[index]]))
                        report(std::format("alternative {} of or does not bind the same locals as the first",
                                           index + 1));
                return locals;
            }
            for (auto const child: pattern.children)
            {
                // Merging the smaller set into the larger one keeps deep patterns fast.
                auto others = std::move(bound[child]);
                if (others.size() > locals.size())
                    std::swap(locals, others);
                locals.merge(others);
                for (auto const& [local, binding]: others)
                    reportTwice(local);
            }
            auto const bindSelf = [&](LocalId local) {
                if (!locals.try_emplace(local, pattern.type, position).second)
                    reportTwice(local);
            };
            if (auto const* bind = std::get_if<BindPattern>(&pattern.kind))
                bindSelf(bind->local);
            else if (auto const* as = std::get_if<AsPattern>(&pattern.kind))
                bindSelf(as->local);
            return locals;
        }

        void reportTwice(LocalId local)
        {
            report(std::format("local {} is bound twice", std::to_underlying(local)));
        }

        Facts& _facts;
        std::span<Generic const> _generics;
        ExprId _where;
    };
} // namespace

std::vector<PatternLocal> checkPattern(
    Facts& facts, PatternId id, TypeId matched, std::span<Generic const> generics, ExprId where)
{
    return PatternChecker { facts, generics, where }.check(id, matched);
}

} // namespace endo::typedtree::validation
