// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <frontend/check/Exhaustiveness.hpp>
#include <frontend/check/PatternMatrix.hpp>
#include <frontend/check/PatternShape.hpp>
#include <frontend/check/Reports.hpp>
#include <frontend/check/UnionCases.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

namespace
{
    /// The cases whose value `try` takes out, so that its arms never get them.
    constexpr auto Successes = std::to_array<std::string_view>({ "Ok", "Some" });

    /// Goes through a file and checks all patterns.
    class CoverageChecker
    {
      public:
        CoverageChecker(TypedFile const& file, Catalogue const& catalogue, Reports& reports):
            _file { file }, _unions { file.resolved, catalogue }, _reports { reports }
        {
        }

        template <typename Node>
        void visit(Node const& node)
        {
            if constexpr (requires { node.node; })
                std::visit([&](auto const& each) { look(node.range, each); }, node.node);
            syntax::forEachChild(node, [&](auto const& child) { visit(child); });
        }

      private:
        // {{{ Where patterns stand

        void look(SourceRange const& /*range*/, syntax::Match const& node)
        {
            checkArms(node.subject->range, node.arms, {});
        }

        void look(SourceRange const& range, syntax::TryWith const& node)
        {
            auto const errorsBefore = _reports.count();
            for (auto const& arm: node.arms)
                refuseSuccess(*arm.pattern);
            if (_reports.count() == errorsBefore)
                checkArms(range, node.arms, successOf(node.arms));
        }

        void look(SourceRange const& /*range*/, syntax::Let const& node)
        {
            for (auto const& binding: node.bindings)
                look(binding);
        }

        void look(SourceRange const& /*range*/, syntax::PropertyDecl const& node)
        {
            for (auto const& accessor: node.accessors)
                look(accessor.function);
        }

        void look(syntax::Binding const& binding)
        {
            checkAlwaysFits(*binding.target);
            look(binding.parameters);
        }

        void look(std::span<syntax::Parameter const> parameters)
        {
            for (auto const& parameter: parameters)
                checkAlwaysFits(*parameter.pattern);
        }

        void look(SourceRange const& /*range*/, syntax::Lambda const& node) { look(node.parameters); }

        void look(SourceRange const& /*range*/, syntax::For const& node) { checkAlwaysFits(*node.pattern); }

        void look(SourceRange const& /*range*/, syntax::Comprehension const& node)
        {
            for (auto const& generator: node.generators)
                checkAlwaysFits(*generator.pattern);
        }

        template <typename Node>
        void look(SourceRange const& /*range*/, Node const& /*node*/)
        {
        }

        // }}}
        // {{{ Checks

        /// @return What inference has to say about some patterns.
        [[nodiscard]] PatternState stateOfAll(std::span<ArmPattern const> arms) const
        {
            auto all = PatternState::Sound;
            for (auto const& arm: arms)
            {
                auto const state = stateOf(*arm.pattern, _file, _unions);
                if (state == PatternState::HasError)
                    return state;
                if (state != PatternState::Sound)
                    all = state;
            }
            return all;
        }

        /// Finds out what some arms cover.
        /// @param range The place for an error that belongs to none of them.
        /// @return The result; none if there is an error.
        [[nodiscard]] std::optional<Coverage> cover(SourceRange const& range,
                                                    std::span<ArmPattern const> arms,
                                                    std::string_view excluded)
        {
            switch (stateOfAll(arms))
            {
                case PatternState::Sound: break;
                case PatternState::HasError: return std::nullopt;
                case PatternState::UnknownUnion:
                    _reports.error(range, "the cases of this type are not known here");
                    return std::nullopt;
            }
            auto result = coverageOf(arms, _file, _unions, excluded);
            if (!result)
            {
                _reports.error(range,
                               "these patterns are too complex to check",
                               "write several matches with fewer arms, one inside of another");
                return std::nullopt;
            }
            for (auto const* const pattern: result->unreachable)
                _reports.warning(pattern->range, "this pattern is never reached", "remove it");
            return std::move(*result);
        }

        void checkArms(SourceRange const& range, std::span<syntax::Arm const> arms, std::string_view excluded)
        {
            auto patterns = std::vector<ArmPattern> {};
            for (auto const& arm: arms)
                patterns.push_back(
                    { .pattern = arm.pattern.get(), .guard = arm.guard ? ArmGuard::When : ArmGuard::None });
            auto const found = cover(range, patterns, excluded);
            if (!found || !found->missing)
                return;
            _reports.error(range,
                           std::format("not every value has an arm, missing: {}", shown(*found->missing)),
                           std::format("write an arm for it: | {} -> …", *found->missing));
        }

        void checkAlwaysFits(syntax::Pattern const& pattern)
        {
            if (isWildcard({ .pattern = &pattern, .element = 0 }))
                return;
            auto const arm = std::array { ArmPattern { .pattern = &pattern, .guard = ArmGuard::None } };
            auto const found = cover(pattern.range, arm, {});
            if (found && found->missing)
                _reports.error(
                    pattern.range,
                    std::format("this pattern does not fit every value, missing: {}", shown(*found->missing)),
                    "use 'match'");
        }

        [[nodiscard]] static std::string_view shown(std::string_view missing)
        {
            return missing == "_" ? std::string_view { "any other value" } : missing;
        }

        // }}}
        // {{{ try

        /// @return The case that `try` handles itself, `Ok` or `Some`.
        [[nodiscard]] std::string_view successOf(std::span<syntax::Arm const> arms) const
        {
            auto const type = arms.empty() ? _file.typeOf.end() : _file.typeOf.find(arms.front().pattern->id);
            if (type == _file.typeOf.end())
                return {};
            return std::holds_alternative<typedtree::OptionType>(_file.types[type->second]) ? "Some" : "Ok";
        }

        /// Reports a pattern for a value that `try` takes out.
        void refuseSuccess(syntax::Pattern const& pattern)
        {
            auto const plain = withoutNames({ .pattern = &pattern, .element = 0 });
            if (auto const* const several = std::get_if<syntax::OrPattern>(&plain.pattern->node))
            {
                for (auto const& each: several->alternatives)
                    refuseSuccess(*each);
                return;
            }
            auto const* const shape = std::get_if<syntax::ConstructorPattern>(&plain.pattern->node);
            if (shape == nullptr || !std::ranges::contains(Successes, shape->name)
                || stateOf(*plain.pattern, _file, _unions) == PatternState::HasError)
                return;
            _reports.error(plain.pattern->range,
                           std::format("'try' has no arm for '{}': it gives the value in it", shape->name),
                           "remove this arm, or use 'match'");
        }

        // }}}

        TypedFile const& _file;
        UnionCases _unions;
        Reports& _reports;
    };
} // namespace

void checkExhaustiveness(TypedFile const& file, Catalogue const& catalogue, Diagnostics& diagnostics)
{
    auto reports = Reports {};
    auto checker = CoverageChecker { file, catalogue, reports };
    for (auto const& statement: file.resolved.file.statements)
        checker.visit(*statement);
    std::move(reports).moveTo(diagnostics);
}

} // namespace endo::frontend
