// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <ranges>
#include <utility>

#include <verifier/Lists.hpp>

namespace endo::verifier
{

namespace
{
    constexpr auto LengthName = "length";
    constexpr auto TailName = "tail";

    /// @return The name of the function that gives an element. A generic function sees the same element with
    /// another sort.
    [[nodiscard]] std::string elementName(Sort sort)
    {
        return std::format("element:{}", std::to_underlying(sort));
    }

    template <typename... Handlers>
    struct Overloaded: Handlers...
    {
        using Handlers::operator()...;
    };
} // namespace

class Lists::Replacement
{
  public:
    Replacement(Lists& lists, TermId from, TermId to) noexcept: _lists { lists }, _from { from }, _to { to }
    {
    }

    [[nodiscard]] TermId in(TermId id)
    {
        if (id == _from)
            return _to;
        if (auto const known = _done.find(id); known != _done.end())
            return known->second;
        auto const result = below(id);
        _done.emplace(id, result);
        return result;
    }

  private:
    [[nodiscard]] TermId below(TermId id)
    {
        auto& terms = _lists._terms;
        // Making another term can move this one.
        auto const term = terms[id];
        if (term.parts.empty())
            return id;
        auto parts = std::vector<TermId> {};
        for (auto const part: term.parts)
            parts.push_back(in(part));
        if (term.operation != Operation::Apply)
            return terms.withParts(id, std::move(parts));
        // Also if nothing changes: in the body of a condition, nothing has been said about these.
        if (auto const meaning = _lists._meanings.find(id); meaning != _lists._meanings.end())
            return _lists.all(inCondition(meaning->second.first), parts.front());
        if (term.text == LengthName)
            return _lists.length(parts.front());
        if (term.text == TailName)
            return _lists.tail(parts.front());
        if (term.text == elementName(term.sort))
            return _lists.element(parts.at(0), parts.at(1), term.sort);
        return terms.apply(term.text, term.sort, std::move(parts));
    }

    [[nodiscard]] ConditionId inCondition(ConditionId id)
    {
        auto const condition = _lists[id];
        // Inside of it, that is another value.
        if (condition.value == _from)
            return id;
        auto const linking = std::exchange(_lists._linking, Linking::No);
        auto const body = Replacement { _lists, _from, _to }.in(condition.body);
        _lists._linking = linking;
        return body == condition.body ? id : _lists.add(body, condition.value);
    }

    Lists& _lists;
    TermId _from;
    TermId _to;
    std::map<TermId, TermId> _done;
};

TermId Lists::length(TermId list)
{
    auto const length = _terms.apply(LengthName, Sort::Integer, { list });
    _terms.always(length, _terms.atMost(_terms.number(0), length));
    return length;
}

TermId Lists::tail(TermId list)
{
    auto const tail = _terms.apply(TailName, Sort::Value, { list });
    auto const size = length(list);
    auto const isEmpty = _terms.equal(size, _terms.number(0));
    _terms.always(tail,
                  _terms.either(isEmpty, _terms.equal(_terms.add(length(tail), _terms.number(1)), size)));
    if (_linking == Linking::Yes && _tails.emplace(list, tail).second)
        for (auto const condition: std::set { _asked[list] })
            linkTail(condition, list, tail);
    return tail;
}

TermId Lists::element(TermId list, TermId index, Sort sort)
{
    auto const element = _terms.apply(elementName(sort), sort, { list, index });
    if (_linking == Linking::Yes && _elements[list].emplace(index, element).second)
        for (auto const condition: std::set { _asked[list] })
            linkElement(condition, list, index, element);
    return element;
}

void Lists::noteLiteral(TermId list, std::vector<TermId> elements, TermId isPossible)
{
    _shapes.emplace(list, Literal { .elements = std::move(elements), .isPossible = isPossible });
}

void Lists::noteCons(TermId list, TermId head, TermId rest, TermId isPossible)
{
    _shapes.emplace(list, Cons { .head = head, .rest = rest, .isPossible = isPossible });
}

void Lists::noteAppend(TermId list, TermId first, TermId second)
{
    _shapes.emplace(list, Append { .first = first, .second = second });
}

std::optional<ConditionId> Lists::condition(Sort sort, std::function<TermId(TermId)> const& evaluate)
{
    auto const linking = std::exchange(_linking, Linking::No);
    auto const value = _terms.unknown(sort);
    auto const first = _terms.size();
    auto const body = evaluate(value);
    auto result = std::optional<ConditionId> {};
    if (_terms[body].sort == Sort::Truth && !hasUnknownFrom(body, first))
    {
        auto height = std::size_t { 0 };
        visitConditions(body,
                        [&](ConditionId inner) { height = std::max(height, (*this)[inner].height + 1); });
        // The same condition has the same term for its value, wherever it stands.
        auto known = _values.find({ sort, height });
        if (known == _values.end())
            known = _values.emplace(std::pair { sort, height }, _terms.unknown(sort)).first;
        result = add(Replacement { *this, value, known->second }.in(body), known->second);
    }
    _linking = linking;
    return result;
}

ConditionId Lists::add(TermId body, TermId value)
{
    auto const next = ConditionId { static_cast<std::uint32_t>(_conditions.size()) };
    auto const [known, isNew] = _ids.try_emplace({ body, value }, next);
    if (isNew)
    {
        auto const own =
            std::ranges::find(_values, value, &std::pair<std::pair<Sort, std::size_t> const, TermId>::second);
        auto height = own->first.second;
        visitConditions(body,
                        [&](ConditionId inner) { height = std::max(height, (*this)[inner].height + 1); });
        _conditions.push_back({ .body = body, .value = value, .height = height });
    }
    return known->second;
}

void Lists::visitConditions(TermId term, std::function<void(ConditionId)> const& visit) const
{
    auto seen = std::set<TermId> {};
    auto open = std::vector { term };
    while (!open.empty())
    {
        auto const id = open.back();
        open.pop_back();
        if (!seen.insert(id).second)
            continue;
        if (auto const meaning = _meanings.find(id); meaning != _meanings.end())
            visit(meaning->second.first);
        open.append_range(_terms[id].parts);
    }
}

bool Lists::hasUnknownFrom(TermId term, std::size_t first) const
{
    auto const isPlaceholder = [&](TermId id) {
        return std::ranges::contains(_values | std::views::values, id);
    };
    auto seen = std::set<TermId> {};
    auto open = std::vector { term };
    while (!open.empty())
    {
        auto const id = open.back();
        open.pop_back();
        if (!seen.insert(id).second)
            continue;
        if (_terms[id].operation == Operation::Symbol && static_cast<std::size_t>(id) >= first
            && !isPlaceholder(id))
            return true;
        if (auto const meaning = _meanings.find(id); meaning != _meanings.end())
            open.push_back((*this)[meaning->second.first].body);
        open.append_range(_terms[id].parts);
    }
    return false;
}

std::optional<TermId> Lists::holdsFor(ConditionId condition, TermId value)
{
    auto const [body, placeholder, height] = (*this)[condition];
    if (_terms[value].sort != _terms[placeholder].sort || _depth >= MaxDepth)
        return std::nullopt;
    ++_depth;
    auto const result = Replacement { *this, placeholder, value }.in(body);
    --_depth;
    return result;
}

TermId Lists::plainAll(ConditionId condition, TermId list)
{
    auto const truth =
        _terms.apply(std::format("all.{}", std::to_underlying(condition)), Sort::Truth, { list });
    _meanings.try_emplace(truth, condition, list);
    return truth;
}

TermId Lists::all(ConditionId condition, TermId list)
{
    if (_linking == Linking::No)
        return plainAll(condition, list);
    if (auto const known = _truths.find({ condition, list }); known != _truths.end())
        return known->second;
    auto const term = _terms[list];
    auto const truth = term.operation == Operation::Choose ? _terms.choose(term.parts.at(0),
                                                                           all(condition, term.parts.at(1)),
                                                                           all(condition, term.parts.at(2)))
                                                           : plainAll(condition, list);
    _truths.emplace(std::pair { condition, list }, truth);
    _asked[list].insert(condition);
    if (term.operation != Operation::Choose)
    {
        _terms.always(truth,
                      _terms.either(_terms.negation(_terms.equal(length(list), _terms.number(0))), truth));
        linkParts(condition, list, truth);
    }
    for (auto const& [index, element]: std::set { _elements[list] })
        linkElement(condition, list, index, element);
    if (auto const tail = _tails.find(list); tail != _tails.end())
        linkTail(condition, list, tail->second);
    return truth;
}

void Lists::linkParts(ConditionId condition, TermId list, TermId truth)
{
    auto const shape = _shapes.find(list);
    if (shape == _shapes.end())
        return;
    auto const isMeant = [&](TermId isPossible, TermId meaning) {
        _terms.always(truth, _terms.either(_terms.negation(isPossible), _terms.equal(truth, meaning)));
    };
    std::visit(Overloaded {
                   [&](Literal const& literal) {
                       auto meaning = _terms.truth(true);
                       for (auto const element: literal.elements)
                       {
                           auto const holds = holdsFor(condition, element);
                           if (!holds)
                               return;
                           meaning = _terms.both(meaning, *holds);
                       }
                       isMeant(literal.isPossible, meaning);
                   },
                   [&](Cons const& cons) {
                       if (auto const holds = holdsFor(condition, cons.head))
                           isMeant(cons.isPossible, _terms.both(*holds, all(condition, cons.rest)));
                   },
                   [&](Append const& append) {
                       isMeant(_terms.truth(true),
                               _terms.both(all(condition, append.first), all(condition, append.second)));
                   },
               },
               shape->second);
}

void Lists::linkElement(ConditionId condition, TermId list, TermId index, TermId element)
{
    auto const holds = holdsFor(condition, element);
    if (!holds)
        return;
    auto const isThere =
        _terms.both(_terms.atMost(_terms.number(0), index), _terms.less(index, length(list)));
    _terms.always(element,
                  _terms.either(_terms.negation(_terms.both(all(condition, list), isThere)), *holds));
}

void Lists::linkTail(ConditionId condition, TermId list, TermId tail)
{
    auto const first = element(list, _terms.number(0), _terms[(*this)[condition].value].sort);
    auto const holds = holdsFor(condition, first);
    if (!holds)
        return;
    auto const isEmpty = _terms.equal(length(list), _terms.number(0));
    _terms.always(
        tail,
        _terms.either(isEmpty,
                      _terms.equal(all(condition, list), _terms.both(*holds, all(condition, tail)))));
}

} // namespace endo::verifier
