// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <deque>
#include <ranges>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include <frontend/check/EndingsGroup.hpp>

namespace endo::frontend
{

namespace
{
    /// Decides about one circle.
    ///
    /// Each function can be reached from the first one. So a parameter of the first one leads to those of the
    /// others, and there is only something to choose where a call passes on the same value twice.
    class CircleDecision
    {
      public:
        /// @param functions All functions; must outlive this object, like the calls.
        /// @param calls The calls in the circle; at least one.
        CircleDecision(std::span<RecursiveFunction const> functions,
                       std::span<RecursiveCall const* const> calls):
            _functions { functions }
        {
            auto from = std::unordered_map<std::size_t, std::vector<RecursiveCall const*>> {};
            for (auto const* const call: calls)
                from[call->caller].push_back(call);
            auto positions = std::unordered_map<std::size_t, std::size_t> { { calls.front()->caller, 0 } };
            auto open = std::deque<std::size_t> { calls.front()->caller };
            _members.push_back(calls.front()->caller);
            while (!open.empty())
            {
                auto const caller = open.front();
                open.pop_front();
                for (auto const* const call: from[caller])
                {
                    auto const [position, isNew] = positions.try_emplace(call->callee, _members.size());
                    auto const edge =
                        Edge { .call = call, .caller = positions.at(caller), .callee = position->second };
                    _edges.push_back(edge);
                    if (!isNew)
                        continue;
                    _members.push_back(call->callee);
                    _arrivals.push_back(edge);
                    open.push_back(call->callee);
                }
            }
        }

        [[nodiscard]] Ending run() const
        {
            auto const isWritten = [&](std::size_t member) {
                return _functions[member].measure.has_value();
            };
            if (std::ranges::all_of(_members, isWritten))
                return Ending::WaitsForProof;
            auto const ending = search();
            // What is written has to be proven, whatever else is known.
            return ending == Ending::Shown && std::ranges::any_of(_members, isWritten) ? Ending::WaitsForProof
                                                                                       : ending;
        }

      private:
        /// A call, with the positions of its functions in the circle.
        struct Edge
        {
            RecursiveCall const* call = nullptr; ///< The call.
            std::size_t caller {};               ///< The position of the function that has it.
            std::size_t callee {};               ///< The position of the function that is called.
        };

        /// The number of the chosen parameter of each function, by position. The last ones can be missing.
        using Choices = std::vector<std::size_t>;

        /// How many ways to choose are tried.
        static constexpr auto MaxTries = 64;

        /// @return The numbers of the parameters of the function at a position.
        [[nodiscard]] auto parametersAt(std::size_t position) const
        {
            return std::views::iota(std::size_t { 0 }, _functions[_members[position]].parameters.size());
        }

        /// @return The best answer that any choice gives.
        [[nodiscard]] Ending search() const
        {
            auto best = Ending::NotShown;
            // The oldest first, so that each parameter of the first function gets its turn.
            auto open = std::deque<Choices> {};
            for (auto const parameter: parametersAt(0))
                open.push_back({ parameter });
            for ([[maybe_unused]] auto const attempt: std::views::iota(0, MaxTries))
            {
                if (open.empty())
                    break;
                auto choices = std::move(open.front());
                open.pop_front();
                if (!complete(choices, open))
                    continue;
                auto const ending = endingWith(choices);
                if (ending == Ending::Shown)
                    return ending;
                if (ending == Ending::WaitsForProof)
                    best = ending;
            }
            return best;
        }

        /// Chooses the parameters that are missing.
        /// @param choices The first ones; gets the others.
        /// @param others Receives what else could have been chosen.
        /// @return Whether there is one for each function.
        [[nodiscard]] bool complete(Choices& choices, std::deque<Choices>& others) const
        {
            while (choices.size() < _members.size())
            {
                auto const& arrival = _arrivals[choices.size() - 1];
                auto const fitting = parametersAt(choices.size())
                                     | std::views::filter([&](std::size_t parameter) {
                                           return relationOf(arrival, choices[arrival.caller], parameter)
                                                  != SizeRelation::Unknown;
                                       })
                                     | std::ranges::to<std::vector>();
                if (fitting.empty())
                    return false;
                for (auto const parameter: fitting | std::views::drop(1))
                {
                    others.push_back(choices);
                    others.back().push_back(parameter);
                }
                choices.push_back(fitting.front());
            }
            return true;
        }

        /// @param choices One parameter for each function.
        /// @return What is known if only these are looked at.
        [[nodiscard]] Ending endingWith(Choices const& choices) const
        {
            auto isLess = false;
            auto isMore = false;
            auto unchanged = std::vector<std::vector<std::size_t>>(_members.size());
            for (auto const& edge: _edges)
            {
                auto const relation = relationOf(edge, choices[edge.caller], choices[edge.callee]);
                if (relation == SizeRelation::Unknown)
                    return Ending::NotShown;
                isLess = isLess || relation == SizeRelation::Less;
                isMore = isMore || relation == SizeRelation::More;
                if (relation == SizeRelation::Same)
                    unchanged[edge.caller].push_back(edge.callee);
            }
            if ((isLess && isMore) || hasCircle(unchanged))
                return Ending::NotShown;
            return isLess || isMore ? Ending::WaitsForProof : Ending::Shown;
        }

        /// @return Whether one can come back to a function, also at once.
        [[nodiscard]] static bool hasCircle(std::vector<std::vector<std::size_t>> const& edges)
        {
            auto const circles = circlesOf(edges);
            return std::ranges::any_of(
                std::views::iota(std::size_t { 0 }, edges.size()), [&](std::size_t from) {
                    return std::ranges::any_of(edges[from],
                                               [&](std::size_t to) { return circles[from] == circles[to]; });
                });
        }

        /// @param from The number of a parameter of the function that has the call.
        /// @param into The number of a parameter of the function that is called.
        /// @return What the call makes of the one for the other: `Same`, `Part`, or `Less` and `More` on the
        ///         way to a limit. All else is `Unknown`.
        [[nodiscard]] SizeRelation relationOf(Edge const& edge, std::size_t from, std::size_t into) const
        {
            auto const& argument = edge.call->arguments[into];
            if (argument.parameter != _functions[_members[edge.caller]].parameters[from])
                return SizeRelation::Unknown;
            switch (argument.relation)
            {
                case SizeRelation::Same:
                case SizeRelation::Part: return argument.relation;
                case SizeRelation::Less:
                case SizeRelation::More:
                    return edge.call->isLimited[into] ? argument.relation : SizeRelation::Unknown;
                case SizeRelation::Unknown:
                case SizeRelation::PartElements:
                case SizeRelation::Divided:
                case SizeRelation::Remainder: break;
            }
            return SizeRelation::Unknown;
        }

        std::span<RecursiveFunction const> _functions;
        std::vector<std::size_t> _members; ///< The functions of the circle, as the calls reach them.
        std::vector<Edge> _edges;          ///< All calls.
        std::vector<Edge> _arrivals;       ///< The first call of each function but the first.
    };
} // namespace

std::vector<std::size_t> circlesOf(std::vector<std::vector<std::size_t>> const& edges)
{
    // Tarjan's algorithm. A group can have any number of functions, so it keeps a stack of its own.
    struct Visit
    {
        std::size_t function {};
        std::size_t next {}; ///< The first edge that was not followed yet.
    };

    constexpr auto None = static_cast<std::size_t>(-1);
    auto order = std::vector<std::size_t>(edges.size(), None);
    auto lowest = std::vector<std::size_t>(edges.size(), None);
    auto circles = std::vector<std::size_t>(edges.size(), None);
    auto waiting = std::vector<std::size_t> {};
    auto visits = std::vector<Visit> {};
    auto count = std::size_t { 0 };
    auto const enter = [&](std::size_t function) {
        order[function] = lowest[function] = count++;
        waiting.push_back(function);
        visits.push_back({ .function = function });
    };
    for (auto const start: std::views::iota(std::size_t { 0 }, edges.size()))
    {
        if (order[start] == None)
            enter(start);
        while (!visits.empty())
        {
            auto const function = visits.back().function;
            if (visits.back().next < edges[function].size())
            {
                auto const callee = edges[function][visits.back().next++];
                if (order[callee] == None)
                    enter(callee);
                else if (circles[callee] == None)
                    lowest[function] = std::min(lowest[function], order[callee]);
                continue;
            }
            visits.pop_back();
            if (!visits.empty())
                lowest[visits.back().function] = std::min(lowest[visits.back().function], lowest[function]);
            if (lowest[function] != order[function])
                continue;
            auto const first = std::ranges::find(waiting, function);
            for (auto const member: std::ranges::subrange { first, waiting.end() })
                circles[member] = function;
            waiting.erase(first, waiting.end());
        }
    }
    return circles;
}

Ending endingOfCircle(std::span<RecursiveFunction const> functions,
                      std::span<RecursiveCall const* const> calls)
{
    return CircleDecision { functions, calls }.run();
}

} // namespace endo::frontend
