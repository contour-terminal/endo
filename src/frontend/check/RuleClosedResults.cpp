// SPDX-License-Identifier: Apache-2.0
#include <array>
#include <format>
#include <variant>

#include <frontend/check/ClosedResults.hpp>
#include <frontend/check/OwnedValues.hpp>
#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>
#include <frontend/check/ValueSources.hpp>
#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend
{

namespace
{
    /// Finds values of a `let use` that leave its block, which has closed them then.
    class ClosedResults: public RuleWalk
    {
      public:
        ClosedResults(RuleInput const& input, Reports& reports):
            _file { input.file },
            _reports { reports },
            _values { input },
            _sources { input.file, _values },
            _tests { .canHold = [this](syntax::NodeId node) { return _values.canHold(node); },
                     .isKnownToHold = [this](syntax::NodeId node) { return _values.isKnownToHold(node); },
                     .givenOnBy = [this](syntax::Expr const& call) { return _sources.givenOnBy(call); },
                     .holdsCode = [this](syntax::NodeId node) { return _values.holdsCode(node); },
                     .canHoldCode = [this](syntax::NodeId node) { return _values.canHoldCode(node); },
                     .isClosing =
                         [this](syntax::Expr const& function) { return _values.isFinishing(function); },
                     // What a function of the caller does with the value can be anything, but a `let use`
                     // says that it does not keep it.
                     .canStay =
                         [this](syntax::Expr const& expr, std::span<typedtree::LocalId const> locals) {
                             return _sources.staysAfter(expr, locals) == Stays::Possibly;
                         } }
        {
        }

        void found(syntax::Expr const& expr, syntax::Block const& node)
        {
            auto closed = ClosedNames {};
            for (auto const& statement: node.statements)
                add(*statement, closed);
            check(expr, closed);
        }

        void found(syntax::Expr const& expr, syntax::LetIn const& node)
        {
            auto closed = ClosedNames {};
            add(*node.definition, closed);
            check(expr, closed);
        }

      private:
        void add(syntax::Stmt const& statement, ClosedNames& closed) const
        {
            auto const* const let = std::get_if<syntax::Let>(&statement.node);
            if (let == nullptr || let->kind != syntax::LetKind::Use)
                return;
            for (auto const& binding: let->bindings)
                syntax::forEachName(*binding.target, [&](syntax::Pattern const& name) {
                    if (auto const* const local = _values.localOf(name.id))
                        closed.emplace(*local,
                                       ClosedName { .text = std::get<syntax::NamePattern>(name.node).name,
                                                    .part = {},
                                                    .holds = ClosedName::Holds::OnlyThis });
                });
        }

        /// @param block What closes the values at its end.
        void check(syntax::Expr const& block, ClosedNames const& closed)
        {
            if (closed.empty())
                return;
            auto const names = withOtherNames(_file, block, closed, _tests);
            auto const results = closedResultsOf(_file, block, names, _tests);
            if (results.empty())
                warnOfUnknown(block, closed, names);
            for (auto const& [range, name, how, node]: results)
            {
                auto const isLater = how == GivenAs::Later;
                _reports.error(
                    range,
                    std::format("'{}' is closed at the end of this block{}",
                                name,
                                isLater ? ", and this runs later" : ""),
                    isLater ? std::format("read what is needed into a list first, or write 'let manual' "
                                          "and give '{}' out too",
                                          name)
                            : "write 'let manual', and close it in the caller");
            }
        }

        /// Warns of values that may be given out in a way that nobody can follow.
        void warnOfUnknown(syntax::Expr const& block, ClosedNames const& closed, ClosedNames const& names)
        {
            auto const isUsedLater = canBeUsedLater(_file, block, names, {}, _tests);
            for (auto const& [local, name]: closed)
            {
                // What a function of the caller makes of the value can be anything, but a `let use` says that
                // it is not the value.
                auto const locals = std::array { local };
                auto const kept = _sources.keptIn(block, locals);
                if (isUsedLater
                    || (kept != Kept::Never && kept != Kept::Nothing
                        && !_sources.isGivenByCallerOnly(block, locals)))
                    _reports.warning(
                        block.range,
                        std::format("'{}' is closed at the end of this block, which may give it out",
                                    name.text),
                        "write 'let manual', and close it in the caller");
            }
        }

        TypedFile const& _file;
        Reports& _reports;
        OwnedValues _values;
        ValueSources _sources;
        ValueTests _tests;
    };
} // namespace

void checkClosedResults(RuleInput const& input, Reports& reports)
{
    auto rule = ClosedResults { input, reports };
    rule.visitAll(input.file.resolved.file);
}

} // namespace endo::frontend
