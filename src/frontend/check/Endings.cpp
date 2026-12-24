// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <concepts>
#include <cstddef>
#include <format>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <frontend/check/Endings.hpp>
#include <frontend/check/EndingsGroup.hpp>
#include <frontend/check/EndingsWalk.hpp>

namespace endo::frontend
{

namespace
{
    /// Decides about what the walk has found.
    class EndingsDecision
    {
      public:
        /// @param found What was found; must outlive this object, like the reports.
        /// @param reports Receives the errors.
        EndingsDecision(Findings const& found, Reports& reports): _found { found }, _reports { reports } {}

        [[nodiscard]] Endings run() &&
        {
            decideFunctions();
            for (auto const& loop: _found.loops)
                decide(loop);
            return std::move(_endings);
        }

      private:
        using Calls = std::vector<RecursiveCall const*>;

        /// How the calls that are left treat a parameter.
        enum class Progress : uint8_t
        {
            None,   ///< One of them can make it larger, or all leave it as it is.
            Parts,  ///< It stays the same or becomes a part of itself.
            Counts, ///< It stays the same or counts in one direction.
        };

        /// A parameter that never gets larger in some calls, and smaller in at least one of them.
        struct Choice
        {
            std::size_t parameter {}; ///< Its number.
            Progress progress {};     ///< What it does.
        };

        // {{{ Functions

        void decideFunctions()
        {
            auto const count = _found.functions.size();
            auto edges = std::vector<std::vector<std::size_t>>(count);
            for (auto const& call: _found.calls)
                edges[call.caller].push_back(call.callee);
            auto const circles = circlesOf(edges);
            auto calls = std::vector<Calls>(count);
            for (auto const& call: _found.calls)
                if (circles[call.caller] == circles[call.callee])
                    calls[call.caller].push_back(&call);
            auto const inCircle = endingsOfCircles(circles, calls);
            auto const changing = changingParameters(calls);
            for (auto const index: std::views::iota(std::size_t { 0 }, count))
            {
                if (calls[index].empty())
                    continue;
                auto const& function = _found.functions[index];
                auto const ending = inCircle.find(circles[index]);
                _endings.functions.emplace(function.name,
                                           ending == inCircle.end()
                                               ? endingOf(function, calls[index])
                                               : EndingOf { .ending = ending->second,
                                                            .range = calls[index].front()->range,
                                                            .measure = {} });
                if (function.measure && !changes(*function.measure, changing))
                    reportMeasure(*function.measure, "one call");
            }
        }

        /// Decides about each circle of more than one function.
        /// @param circles The number of the circle of each function.
        /// @param calls The calls in circles, for each function.
        /// @return By the numbers of the circles.
        [[nodiscard]] std::unordered_map<std::size_t, Ending> endingsOfCircles(
            std::vector<std::size_t> const& circles, std::vector<Calls> const& calls) const
        {
            auto together = std::unordered_map<std::size_t, Calls> {};
            for (auto const* const call: calls | std::views::join)
                together[circles[call->caller]].push_back(call);
            // One function alone can also compare several parameters in an order.
            std::erase_if(together, [](auto const& circle) {
                return std::ranges::all_of(
                    circle.second, [](RecursiveCall const* call) { return call->caller == call->callee; });
            });
            auto endings = std::unordered_map<std::size_t, Ending> {};
            for (auto const& [circle, all]: together)
                endings.emplace(circle, endingOfCircle(_found.functions, all));
            return endings;
        }

        /// @param all The calls of a function to itself.
        [[nodiscard]] EndingOf endingOf(RecursiveFunction const& function, Calls const& all) const
        {
            auto ending = EndingOf { .ending = Ending::Shown, .range = all.front()->range, .measure = {} };
            auto left = all;
            // Each round takes a parameter that never gets larger in the calls that are left, and drops those
            // that make it smaller. This finds any order in which the parameters can be compared.
            while (!left.empty())
            {
                auto const choice = choose(function, all, left);
                if (!choice)
                {
                    ending = { .ending = Ending::NotShown,
                               .range = left.front()->range,
                               .measure = measureFor(function, all) };
                    break;
                }
                auto const isSmaller = [&](RecursiveCall const* call) {
                    return call->arguments[choice->parameter].relation != SizeRelation::Same;
                };
                if (choice->progress == Progress::Counts && ending.ending == Ending::Shown)
                    ending = { .ending = Ending::WaitsForProof,
                               .range = (*std::ranges::find_if(left, isSmaller))->range,
                               .measure = {} };
                std::erase_if(left, isSmaller);
            }
            // What is written has to be proven, whatever else is known.
            if (function.measure)
                ending = { .ending = Ending::WaitsForProof, .range = ending.range, .measure = {} };
            return ending;
        }

        /// @param all All calls of a function to itself.
        /// @param left Those that are left.
        /// @return The parameter to take next. One that needs no proof comes first.
        [[nodiscard]] std::optional<Choice> choose(RecursiveFunction const& function,
                                                   Calls const& all,
                                                   Calls const& left) const
        {
            auto counting = std::optional<Choice> {};
            for (auto const index: std::views::iota(std::size_t { 0 }, function.parameters.size()))
            {
                auto const progress = progressOf(function, index, all, left);
                if (progress == Progress::Parts)
                    return Choice { .parameter = index, .progress = progress };
                if (progress == Progress::Counts && !counting)
                    counting = Choice { .parameter = index, .progress = progress };
            }
            return counting;
        }

        [[nodiscard]] Progress progressOf(RecursiveFunction const& function,
                                          std::size_t index,
                                          Calls const& all,
                                          Calls const& left) const
        {
            auto const relations = relationsIn(function, index, left);
            auto const only = [&](std::initializer_list<SizeRelation> allowed) {
                return std::ranges::all_of(
                    relations, [&](SizeRelation each) { return std::ranges::contains(allowed, each); });
            };
            if (only({ SizeRelation::Same }))
                return Progress::None;
            if (only({ SizeRelation::Same, SizeRelation::Part }))
                return Progress::Parts;
            // A number has no end if no condition stops it, or if it also counts in the other direction.
            auto const everywhere = relationsIn(function, index, all);
            auto const isOneWay = !std::ranges::contains(everywhere, SizeRelation::Less)
                                  || !std::ranges::contains(everywhere, SizeRelation::More);
            auto const isLimited = std::ranges::all_of(left, [&](RecursiveCall const* call) {
                return call->arguments[index].relation == SizeRelation::Same || call->isLimited[index];
            });
            return isLimited && isOneWay
                           && only({ SizeRelation::Same, SizeRelation::Less, SizeRelation::More })
                       ? Progress::Counts
                       : Progress::None;
        }

        /// @return What each call passes on for a parameter, compared with that parameter.
        [[nodiscard]] static std::vector<SizeRelation> relationsIn(RecursiveFunction const& function,
                                                                   std::size_t index,
                                                                   Calls const& calls)
        {
            return calls | std::views::transform([&](RecursiveCall const* call) {
                       auto const& argument = call->arguments[index];
                       return argument.parameter == function.parameters[index] ? argument.relation
                                                                               : SizeRelation::Unknown;
                   })
                   | std::ranges::to<std::vector>();
        }

        /// @return The parameter that gets smaller by a division in some calls and stays in the others; empty
        ///         if there is none.
        [[nodiscard]] std::string measureFor(RecursiveFunction const& function, Calls const& calls) const
        {
            for (auto const index: std::views::iota(std::size_t { 0 }, function.parameters.size()))
            {
                auto const relations = relationsIn(function, index, calls);
                auto const isDivided = [](SizeRelation each) {
                    return each == SizeRelation::Divided || each == SizeRelation::Remainder;
                };
                if (std::ranges::any_of(relations, isDivided)
                    && std::ranges::all_of(relations, [&](SizeRelation each) {
                           return each == SizeRelation::Same || isDivided(each);
                       }))
                    return _found.parameters[std::to_underlying(function.parameters[index])].name;
            }
            return {};
        }

        // }}}
        // {{{ Loops

        void decide(FoundLoop const& loop)
        {
            if (loop.measure && !changes(*loop.measure, loop))
                reportMeasure(*loop.measure, "one round");
            if (!loop.whileNode)
                return;
            auto const isCounting = std::ranges::any_of(
                loop.compared, [&](VariableBound const& compared) { return counts(loop, compared); });
            auto const isWaiting = loop.measure || isCounting;
            _endings.loops.emplace(*loop.whileNode,
                                   EndingOf { .ending = isWaiting ? Ending::WaitsForProof : Ending::NotShown,
                                              .range = loop.range,
                                              .measure = isWaiting ? std::string {} : measureFor(loop) });
        }

        /// @return Whether nothing but the assignments in a loop changes a variable, and all of these in the
        ///         same way.
        [[nodiscard]] bool hasOnlyStep(FoundLoop const& loop, std::size_t variable, SizeRelation step) const
        {
            auto const& changed = _found.variables[variable];
            return !(changed.isRef && changed.isEscaped) && !changed.isAssignedElsewhere
                   && std::ranges::contains(loop.changes, variable, &FoundChange::variable)
                   && std::ranges::all_of(loop.changes, [&](FoundChange const& change) {
                          return change.variable != variable || change.step == step;
                      });
        }

        /// @return Whether a loop counts a variable to the limit that its condition names.
        [[nodiscard]] bool counts(FoundLoop const& loop, VariableBound const& compared) const
        {
            auto const variable = compared.variable;
            auto const isStep = [&](SizeRelation step) {
                return leadsTo(step, compared.bound) && hasOnlyStep(loop, variable, step);
            };
            return (isStep(SizeRelation::Less) || isStep(SizeRelation::More))
                   && std::ranges::any_of(loop.changes, [&](FoundChange const& change) {
                          return change.variable == variable && change.isCertain;
                      });
        }

        /// @return The variable that a loop only divides; empty if there is none.
        [[nodiscard]] std::string measureFor(FoundLoop const& loop) const
        {
            auto const found = std::ranges::find_if(loop.compared, [&](VariableBound const& compared) {
                return hasOnlyStep(loop, compared.variable, SizeRelation::Divided);
            });
            return found == loop.compared.end() ? std::string {} : _found.variables[found->variable].name;
        }

        // }}}
        // {{{ Written measures

        /// Finds the parameters that do not stay the same while the functions of a circle call each other.
        /// @param calls The calls in circles, for each function.
        /// @return For each parameter whether it can change.
        [[nodiscard]] std::vector<bool> changingParameters(std::vector<Calls> const& calls) const
        {
            auto changing = std::vector<bool>(_found.parameters.size());
            // For each parameter those that another function gets it as.
            auto passedOn = std::vector<std::vector<ParameterId>>(_found.parameters.size());
            auto open = std::vector<ParameterId> {};
            auto const add = [&](ParameterId parameter) {
                if (!changing[std::to_underlying(parameter)])
                    open.push_back(parameter);
                changing[std::to_underlying(parameter)] = true;
            };
            for (auto const* const call: calls | std::views::join)
                for (auto const& [parameter, argument]:
                     std::views::zip(_found.functions[call->callee].parameters, call->arguments))
                {
                    if (argument.relation != SizeRelation::Same
                        || (call->caller == call->callee && argument.parameter != parameter))
                        add(parameter);
                    else
                        passedOn[std::to_underlying(argument.parameter)].push_back(parameter);
                }
            addMixed(passedOn, add);
            while (!open.empty())
            {
                auto const parameter = open.back();
                open.pop_back();
                std::ranges::for_each(passedOn[std::to_underlying(parameter)], add);
            }
            return changing;
        }

        /// Finds parameters that get the value of another one of the same function on the way round a circle,
        /// as when two change places.
        /// @param passedOn For each parameter those that another function gets it as.
        /// @param add Called with each parameter that a value of such a mixture can reach.
        void addMixed(std::vector<std::vector<ParameterId>> const& passedOn,
                      std::invocable<ParameterId> auto const& add) const
        {
            // Parameters that are connected have one value, or change it among themselves.
            auto groups =
                std::views::iota(std::size_t { 0 }, passedOn.size()) | std::ranges::to<std::vector>();
            auto const groupOf = [&](std::size_t parameter) {
                while (groups[parameter] != parameter)
                    parameter = groups[parameter] = groups[groups[parameter]];
                return parameter;
            };
            for (auto const from: std::views::iota(std::size_t { 0 }, passedOn.size()))
                for (auto const to: passedOn[from])
                    groups[groupOf(from)] = groupOf(std::to_underlying(to));
            auto mixed = std::unordered_set<std::size_t> {};
            for (auto const& function: _found.functions)
            {
                auto seen = std::unordered_set<std::size_t> {};
                for (auto const parameter: function.parameters)
                    if (auto const group = groupOf(std::to_underlying(parameter)); !seen.insert(group).second)
                        mixed.insert(group);
            }
            for (auto const parameter: std::views::iota(std::size_t { 0 }, passedOn.size()))
                if (mixed.contains(groupOf(parameter)))
                    add(ParameterId { static_cast<std::underlying_type_t<ParameterId>>(parameter) });
        }

        [[nodiscard]] bool changes(WrittenMeasure const& measure, std::vector<bool> const& changing) const
        {
            return measure.namesChange
                   || std::ranges::any_of(
                       measure.parameters,
                       [&](ParameterId parameter) { return changing[std::to_underlying(parameter)]; })
                   || std::ranges::any_of(measure.variables, [&](std::size_t variable) {
                          return _found.variables[variable].isAssigned;
                      });
        }

        [[nodiscard]] bool changes(WrittenMeasure const& measure, FoundLoop const& loop) const
        {
            return measure.namesChange || std::ranges::any_of(measure.variables, [&](std::size_t variable) {
                       return _found.variables[variable].isAssignedElsewhere
                              || std::ranges::contains(loop.changes, variable, &FoundChange::variable);
                   });
        }

        /// @param step What stands between two values of the measure: `one call` or `one round`.
        void reportMeasure(WrittenMeasure const& measure, std::string_view step)
        {
            _reports.error(measure.range,
                           std::format("nothing in this 'decreases' changes from {} to the next", step),
                           "name what gets smaller, or write: uses diverge");
        }

        // }}}

        Findings const& _found;
        Reports& _reports;
        Endings _endings;
    };
} // namespace

Endings findEndings(TypedFile const& file,
                    Catalogue const& catalogue,
                    ModuleExports const& imported,
                    Reports& reports)
{
    auto const found = findRepetitions(file, catalogue, imported);
    return EndingsDecision { found, reports }.run();
}

} // namespace endo::frontend
