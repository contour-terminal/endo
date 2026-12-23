// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/PatternMatrix.hpp>
#include <frontend/check/PatternShape.hpp>
#include <frontend/syntax/StringEscape.hpp>

namespace endo::frontend
{

namespace
{
    /// The number of a place in the value; the whole value is 0. The parts of a value are numbered when it is
    /// split by their shape, and have other numbers in each branch of the walk.
    using Place = uint32_t;

    /// The end of a list that is linked by indices.
    constexpr auto Nothing = std::numeric_limits<uint32_t>::max();

    /// What a pattern says about a place. Places that it takes with any value have none.
    struct Entry
    {
        Place place = 0;
        PatternCell cell;
    };

    /// An arm, or one of the ways in which its alternatives can be chosen.
    struct Row
    {
        uint32_t arm = 0;           ///< Its index.
        uint32_t choice = Nothing;  ///< The last alternative that was chosen, in Walk::_choices.
        std::vector<Entry> entries; ///< What is left to look at.
    };

    /// An alternative that was chosen.
    struct Choice
    {
        syntax::Pattern const* pattern = nullptr;
        uint32_t previous = Nothing; ///< The one chosen before.
    };

    /// What is known about a place of the value in a branch of the walk.
    struct Fact
    {
        Place place = 0;
        ShapeFamily family {};
        /// What to write for it: the name of a case, or a literal; empty for any other literal.
        std::string text;
        Place firstPart = 0;            ///< The number of its first part; the others follow.
        std::vector<std::string> parts; ///< The names of its parts, which are empty except for fields.
        /// Whether it is a case that no arm names, and holds something.
        CaseContent unnamed = CaseContent::Nothing;
        /// Whether a type of the program has a case of the same name, so that a pattern cannot name this one.
        bool isHidden = false;
        uint32_t previous = Nothing; ///< The fact that was found before.
    };

    /// A part of the matrix: the rows that can take the values for which some facts hold.
    struct Part
    {
        std::vector<Row> rows;
        uint32_t fact = Nothing; ///< The last of the facts, in Walk::_facts.
    };

    /// @return A literal as it is written in a pattern.
    [[nodiscard]] std::string literalText(PatternCell cell)
    {
        auto const* const pattern = std::get_if<syntax::LiteralPattern>(&withoutNames(cell).pattern->node);
        if (pattern == nullptr)
            return {};
        if (auto const* const text = std::get_if<syntax::StringLit>(&pattern->literal->node))
            return std::format("\"{}\"", syntax::escapedText(text->value));
        auto const* const number = std::get_if<syntax::NumberLit>(&pattern->literal->node);
        if (number == nullptr)
            return "()";
        if (!number->unit)
            return number->text;
        auto const* const unit = syntax::findRow(syntax::UnitInfos, *number->unit, &syntax::UnitInfo::unit);
        return std::format("{}{}", number->text, unit == nullptr ? std::string_view {} : unit->name);
    }

    // {{{ The missing pattern

    /// Writes the pattern that some facts describe.
    class PatternWriter
    {
      public:
        /// What the pattern is for.
        enum class Purpose : uint8_t
        {
            Message, ///< To name what is missing.
            Arm,     ///< To be written into the program.
        };

        PatternWriter(std::vector<Fact> const& facts, uint32_t last, Purpose purpose): _purpose { purpose }
        {
            for (auto index = last; index != Nothing; index = facts[index].previous)
                _facts.emplace(facts[index].place, &facts[index]);
        }

        /// @return The pattern; `_` if the facts tell nothing that helps to find a value.
        [[nodiscard]] std::string write() const
        {
            auto const tellsMore = std::ranges::any_of(_facts, [](auto const& entry) {
                return entry.second->family == ShapeFamily::Cases || !entry.second->text.empty();
            });
            return tellsMore ? write(0, Position::Free, 0) : "_";
        }

      private:
        /// Where a pattern stands. This decides about parentheses.
        enum class Position : uint8_t
        {
            Free,     ///< Nothing is around it, or a bracket or comma.
            Head,     ///< In front of a `::`.
            Argument, ///< Behind the name of a case.
        };

        /// Beyond this depth, everything is `_`: the message is meant to be read.
        static constexpr auto MaxShownDepth = 12;

        [[nodiscard]] std::string write(Place place, Position position, int depth) const
        {
            auto const found = _facts.find(place);
            if (found == _facts.end() || depth == MaxShownDepth)
                return "_";
            auto const& fact = *found->second;
            if (fact.family == ShapeFamily::Single)
                return writeSingle(fact, position, depth);
            if (fact.text.empty() || (fact.isHidden && _purpose == Purpose::Arm))
                return "_";
            if (fact.text == "::")
            {
                auto const hasParts = !fact.parts.empty();
                auto const head = hasParts ? write(fact.firstPart, Position::Head, depth + 1) : "_";
                auto const tail = hasParts ? write(fact.firstPart + 1, Position::Free, depth + 1) : "_";
                return inParentheses(std::format("{} :: {}", head, tail), position != Position::Free);
            }
            if (fact.parts.empty() && fact.unnamed == CaseContent::Nothing)
                return fact.text;
            auto const argument =
                fact.parts.empty() ? "_" : write(fact.firstPart, Position::Argument, depth + 1);
            return inParentheses(std::format("{} {}", fact.text, argument), position == Position::Argument);
        }

        [[nodiscard]] std::string writeSingle(Fact const& fact, Position position, int depth) const
        {
            if (fact.parts.empty())
                return "_";
            auto const isRecord = !fact.parts.front().empty();
            auto text = std::string {};
            auto saysMore = false;
            for (auto const index: std::views::iota(Place { 0 }, static_cast<Place>(fact.parts.size())))
            {
                auto const part = write(fact.firstPart + index, Position::Free, depth + 1);
                saysMore = saysMore || part != "_";
                if (isRecord && part == "_")
                    continue;
                if (isRecord)
                    text += std::format("{} = {}; ", fact.parts[index], part);
                else
                    text += std::format("{}{}", index == 0 ? "" : ", ", part);
            }
            // Behind a case, `_` stands for all its parts.
            if (!saysMore && (isRecord || position == Position::Argument))
                return "_";
            return isRecord ? std::format("{{ {}_ }}", text) : std::format("({})", text);
        }

        [[nodiscard]] static std::string inParentheses(std::string text, bool areNeeded)
        {
            return areNeeded ? std::format("({})", text) : text;
        }

        std::unordered_map<Place, Fact const*> _facts;
        Purpose _purpose;
    };

    // }}}
    // {{{ The walk

    /// Splits the matrix until it is known for every value which arm takes it.
    ///
    /// The walk is no recursion, since a list pattern can have thousands of elements.
    class Walk
    {
      public:
        Walk(TypedFile const& file, UnionCases const& unions, std::string_view excluded):
            _file { file }, _unions { unions }, _excluded { excluded }
        {
        }

        [[nodiscard]] std::expected<Coverage, CoverageError> run(std::span<ArmPattern const> arms) &&
        {
            _arms = arms;
            _isReached.resize(arms.size());
            auto all = Part {};
            for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(arms.size())))
            {
                auto row = Row { .arm = index };
                add(row, 0, { .pattern = arms[index].pattern, .element = 0 });
                all.rows.push_back(std::move(row));
            }
            _todo.push_back(std::move(all));
            while (!_todo.empty())
            {
                auto const part = std::move(_todo.back());
                _todo.pop_back();
                look(part);
                if (_steps > MaxCoverageSteps)
                    return std::unexpected { CoverageError::TooComplex };
            }
            return Coverage { .missing = std::move(_missing), .unreachable = unreachable() };
        }

      private:
        /// A shape in a column, or all others, with the rows that take it.
        struct Branch
        {
            Part part;
            std::size_t order = 0; ///< Smaller ones are looked at first.
        };

        /// Adds what a pattern says about a place, if it says something.
        static void add(Row& row, Place place, PatternCell cell)
        {
            if (!isWildcard(cell))
                row.entries.push_back({ .place = place, .cell = withoutNames(cell) });
        }

        /// @return Whether a row takes all values that get to it, so that those behind it get none.
        [[nodiscard]] bool takesAll(Row const& row) const
        {
            return row.entries.empty() && _arms[row.arm].guard == ArmGuard::None;
        }

        void look(Part const& part)
        {
            for (auto const& row: part.rows)
            {
                ++_steps;
                if (!row.entries.empty())
                {
                    split(part, row.entries.front().place);
                    return;
                }
                markReached(row);
                if (takesAll(row))
                    return;
            }
            if (!_missing)
                _missing = MissingPattern {
                    .text = PatternWriter { _facts, part.fact, PatternWriter::Purpose::Message }.write(),
                    .arm = PatternWriter { _facts, part.fact, PatternWriter::Purpose::Arm }.write(),
                };
        }

        void markReached(Row const& row)
        {
            _isReached[row.arm] = true;
            for (auto index = row.choice; index != Nothing; index = _choices[index].previous)
            {
                ++_steps;
                _reachedChoices.insert(_choices[index].pattern);
            }
        }

        // {{{ Splitting

        /// The branches while a part is split by the shapes at one place.
        struct Split
        {
            Place place = 0;
            uint32_t fact = Nothing;                            ///< The last fact of the whole.
            std::vector<Branch> branches;                       ///< One for each shape that a row names.
            std::unordered_map<std::string, std::size_t> byKey; ///< Their indices.
            std::vector<Row> others;                            ///< The rows for every other shape.
            ShapeFamily family {};                              ///< What the shapes are.
            std::span<UnionCase const> cases;                   ///< See PatternShape.
            std::string prefix;                                 ///< See PatternShape.
            std::optional<std::size_t> values;                  ///< See PatternShape.
        };

        void split(Part const& part, Place place)
        {
            auto split = Split { .place = place, .fact = part.fact };
            for (auto const& row: part.rows)
            {
                _steps += row.entries.size() + 1;
                if (_steps > MaxCoverageSteps)
                    return;
                auto const entry = std::ranges::find(row.entries, place, &Entry::place);
                if (entry == row.entries.end())
                {
                    addToAll(split, row);
                    continue;
                }
                auto rest = Row { .arm = row.arm, .choice = row.choice };
                std::ranges::remove_copy(row.entries, std::back_inserter(rest.entries), place, &Entry::place);
                addAlternatives(split, rest, entry->cell);
            }
            finish(std::move(split));
        }

        /// Adds a row for each alternative of an entry.
        void addAlternatives(Split& split, Row const& rest, PatternCell cell)
        {
            /// An alternative, and the last choice that led to it.
            struct Alternative
            {
                PatternCell cell;
                uint32_t choice = Nothing;
            };

            auto todo = std::vector { Alternative { .cell = cell, .choice = rest.choice } };
            while (!todo.empty() && _steps <= MaxCoverageSteps)
            {
                auto const next = todo.back();
                todo.pop_back();
                auto const plain = withoutNames(next.cell);
                if (auto const* const several = std::get_if<syntax::OrPattern>(&plain.pattern->node))
                {
                    for (auto const& each: several->alternatives | std::views::reverse)
                    {
                        _choices.push_back({ .pattern = each.get(), .previous = next.choice });
                        todo.push_back({ .cell = { .pattern = each.get(), .element = 0 },
                                         .choice = static_cast<uint32_t>(_choices.size() - 1) });
                    }
                    continue;
                }
                _steps += rest.entries.size() + 1;
                auto row = rest;
                row.choice = next.choice;
                if (auto const shape = shapeOf(plain, _file, _unions))
                    addToBranch(split, std::move(row), *shape, plain);
                else
                    addToAll(split, row);
            }
        }

        /// Adds a row that takes every shape at the place.
        void addToAll(Split& split, Row const& row)
        {
            for (auto& branch: split.branches)
                addCopy(branch.part.rows, row);
            addCopy(split.others, row);
        }

        void addCopy(std::vector<Row>& rows, Row const& row)
        {
            ++_steps;
            if (_steps > MaxCoverageSteps || (!rows.empty() && takesAll(rows.back())))
                return;
            _steps += row.entries.size();
            rows.push_back(row);
        }

        void addToBranch(Split& split, Row row, PatternShape const& shape, PatternCell cell)
        {
            auto const [known, isNew] = split.byKey.emplace(shape.key, split.branches.size());
            if (isNew)
                startBranch(split, shape, cell);
            auto& part = split.branches[known->second].part;
            if (!part.rows.empty() && takesAll(part.rows.back()))
                return;
            for (auto const& [index, each]: std::views::zip(std::views::iota(Place { 0 }), shape.parts))
            {
                ++_steps;
                add(row, partOf(_facts[part.fact], index, each.name), each.cell);
            }
            part.rows.push_back(std::move(row));
        }

        /// Finds the number of a part. The patterns of a record can name different fields, so those are found
        /// by their names, and a new one is added. That keeps the numbers in a row: a record has one shape,
        /// so no other branch takes numbers in between.
        [[nodiscard]] Place partOf(Fact& fact, Place index, std::string const& name)
        {
            if (name.empty())
                return fact.firstPart + index;
            auto const found = std::ranges::find(fact.parts, name);
            auto const position = static_cast<Place>(found - fact.parts.begin());
            _steps += position;
            if (found == fact.parts.end())
            {
                fact.parts.push_back(name);
                ++_nextPlace;
            }
            return fact.firstPart + position;
        }

        /// @return See Fact::text.
        [[nodiscard]] static std::string textOf(PatternShape const& shape, PatternCell cell)
        {
            switch (shape.family)
            {
                case ShapeFamily::Single: break;
                case ShapeFamily::Cases: return shape.prefix + shape.key;
                case ShapeFamily::Literal: return literalText(cell);
            }
            return {};
        }

        void startBranch(Split& split, PatternShape const& shape, PatternCell cell)
        {
            split.family = shape.family;
            split.cases = shape.cases;
            split.prefix = shape.prefix;
            split.values = shape.values;
            auto fact = Fact { .place = split.place,
                               .family = shape.family,
                               .text = textOf(shape, cell),
                               .firstPart = _nextPlace,
                               .parts = {},
                               .unnamed = CaseContent::Nothing,
                               .previous = split.fact };
            for (auto const& part: shape.parts)
                fact.parts.push_back(part.name);
            _nextPlace += static_cast<Place>(shape.parts.size());
            _facts.push_back(std::move(fact));

            auto rows = std::vector<Row> {};
            for (auto const& row: split.others)
                addCopy(rows, row);
            split.branches.push_back(
                { .part = { .rows = std::move(rows), .fact = static_cast<uint32_t>(_facts.size() - 1) },
                  .order = orderOf(split, shape.key) });
        }

        /// @return Where a shape stands among those of its type.
        [[nodiscard]] static std::size_t orderOf(Split const& split, std::string_view key)
        {
            if (split.family != ShapeFamily::Cases)
                return split.branches.size();
            return static_cast<std::size_t>(std::ranges::find(split.cases, key, &UnionCase::name)
                                            - split.cases.begin());
        }

        /// Puts the branches on the list of what is left to do.
        void finish(Split split)
        {
            addOthers(split);
            std::ranges::sort(split.branches, std::ranges::greater {}, &Branch::order);
            std::ranges::move(split.branches | std::views::transform(&Branch::part),
                              std::back_inserter(_todo));
        }

        /// Adds a branch for the shapes that no row names, if there are any.
        void addOthers(Split& split)
        {
            auto fact = Fact { .place = split.place, .family = split.family, .previous = split.fact };
            auto order = std::numeric_limits<std::size_t>::max();
            // Without a shape, all rows take everything there.
            if (!split.branches.empty())
            {
                if (split.family == ShapeFamily::Single || split.values == split.branches.size())
                    return;
                if (split.family == ShapeFamily::Cases)
                {
                    _steps += split.cases.size();
                    auto const unnamed = std::ranges::find_if(split.cases, [&](UnionCase const& each) {
                        return !split.byKey.contains(each.name) && !isExcluded(split.place, each.name);
                    });
                    if (unnamed == split.cases.end())
                        return;
                    auto const isClear = !split.prefix.empty() && !unnamed->isShared;
                    fact.text = isClear ? split.prefix + unnamed->name : unnamed->clearName;
                    if (fact.text.empty())
                    {
                        fact.text = unnamed->name;
                        fact.isHidden = true;
                    }
                    fact.unnamed = unnamed->content;
                    order = static_cast<std::size_t>(unnamed - split.cases.begin());
                }
            }
            _facts.push_back(std::move(fact));
            split.branches.push_back({ .part = { .rows = std::move(split.others),
                                                 .fact = static_cast<uint32_t>(_facts.size() - 1) },
                                       .order = order });
        }

        /// @return Whether the whole value never is a case.
        [[nodiscard]] bool isExcluded(Place place, std::string_view name) const
        {
            return place == 0 && !_excluded.empty() && name == _excluded;
        }

        // }}}

        /// @return The patterns of arms and alternatives that were not reached.
        [[nodiscard]] std::vector<syntax::Pattern const*> unreachable() const
        {
            auto found = std::vector<syntax::Pattern const*> {};
            for (auto const& [arm, isReached]: std::views::zip(_arms, _isReached))
            {
                if (isReached)
                    collectUnreached(*arm.pattern, found);
                else
                    found.push_back(arm.pattern);
            }
            return found;
        }

        void collectUnreached(syntax::Pattern const& pattern,
                              std::vector<syntax::Pattern const*>& found) const
        {
            auto const isChoice = std::holds_alternative<syntax::OrPattern>(pattern.node);
            syntax::forEachChild(pattern, [&](auto const& child) {
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Pattern>)
                {
                    if (isChoice && !_reachedChoices.contains(&child))
                        found.push_back(&child);
                    else
                        collectUnreached(child, found);
                }
            });
        }

        TypedFile const& _file;
        UnionCases const& _unions;
        std::string_view _excluded;
        std::span<ArmPattern const> _arms;
        std::vector<bool> _isReached; ///< For each arm.
        std::unordered_set<syntax::Pattern const*> _reachedChoices;
        std::vector<Choice> _choices;
        std::vector<Fact> _facts;
        std::vector<Part> _todo; ///< The last one is looked at next.
        std::optional<MissingPattern> _missing;
        Place _nextPlace = 1;
        std::size_t _steps = 0;
    };

    // }}}
} // namespace

std::expected<Coverage, CoverageError> coverageOf(std::span<ArmPattern const> arms,
                                                  TypedFile const& file,
                                                  UnionCases const& unions,
                                                  std::string_view excluded)
{
    return Walk { file, unions, excluded }.run(arms);
}

} // namespace endo::frontend
