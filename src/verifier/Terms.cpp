// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <charconv>
#include <format>
#include <optional>
#include <set>
#include <utility>

#include <verifier/Terms.hpp>

namespace endo::verifier
{

namespace
{
    /// @return A short number, to compute with it; nothing for any other term.
    [[nodiscard]] std::optional<std::int64_t> valueOf(Term const& term)
    {
        // Two of these can be multiplied without overflow.
        constexpr auto MostDigits = std::size_t { 9 };
        if (term.operation != Operation::Number || term.text.size() > MostDigits)
            return std::nullopt;
        auto value = std::int64_t { 0 };
        std::from_chars(term.text.data(), term.text.data() + term.text.size(), value);
        return value;
    }
} // namespace

TermId Terms::make(Term term)
{
    auto const next = TermId { static_cast<std::uint32_t>(_terms.size()) };
    auto const [entry, isNew] = _ids.try_emplace(term, next);
    if (isNew)
        _terms.push_back(std::move(term));
    return entry->second;
}

TermId Terms::unknown(Sort sort, std::string_view name)
{
    auto const id = make({ .operation = Operation::Symbol,
                           .sort = sort,
                           .text = std::format("v{}", _terms.size()),
                           .parts = {} });
    if (!name.empty())
        _names.emplace(id, name);
    return id;
}

TermId Terms::number(std::string digits)
{
    return make(
        { .operation = Operation::Number, .sort = Sort::Integer, .text = std::move(digits), .parts = {} });
}

TermId Terms::number(std::int64_t value)
{
    return number(std::to_string(value));
}

TermId Terms::truth(bool value)
{
    auto const isTrue = make({ .operation = Operation::True, .sort = Sort::Truth, .text = {}, .parts = {} });
    return value
               ? isTrue
               : make({ .operation = Operation::Not, .sort = Sort::Truth, .text = {}, .parts = { isTrue } });
}

bool Terms::isFalse(TermId term) const
{
    auto const& node = (*this)[term];
    return node.operation == Operation::Not && isTrue(node.parts.front());
}

TermId Terms::add(TermId left, TermId right)
{
    auto const first = valueOf((*this)[left]);
    auto const second = valueOf((*this)[right]);
    if (first && second)
        return number(*first + *second);
    if (first == 0)
        return right;
    if (second == 0)
        return left;
    return make({ .operation = Operation::Add, .sort = Sort::Integer, .text = {}, .parts = { left, right } });
}

TermId Terms::subtract(TermId left, TermId right)
{
    auto const first = valueOf((*this)[left]);
    auto const second = valueOf((*this)[right]);
    if (first && second)
        return number(*first - *second);
    if (second == 0)
        return left;
    return make(
        { .operation = Operation::Subtract, .sort = Sort::Integer, .text = {}, .parts = { left, right } });
}

TermId Terms::multiply(TermId left, TermId right)
{
    auto const first = valueOf((*this)[left]);
    auto const second = valueOf((*this)[right]);
    if (first && second)
        return number(*first * *second);
    if (first == 1)
        return right;
    if (second == 1)
        return left;
    return make(
        { .operation = Operation::Multiply, .sort = Sort::Integer, .text = {}, .parts = { left, right } });
}

TermId Terms::quotient(TermId left, TermId right)
{
    auto const divide = [&](TermId dividend) {
        return make({ .operation = Operation::Divide,
                      .sort = Sort::Integer,
                      .text = {},
                      .parts = { dividend, right } });
    };
    // For a dividend from 0 on, the solver rounds to zero as well.
    auto const zero = number(0);
    return choose(atMost(zero, left), divide(left), subtract(zero, divide(subtract(zero, left))));
}

TermId Terms::remainder(TermId left, TermId right)
{
    return subtract(left, multiply(right, quotient(left, right)));
}

TermId Terms::less(TermId left, TermId right)
{
    if (left == right)
        return truth(false);
    auto const first = valueOf((*this)[left]);
    auto const second = valueOf((*this)[right]);
    if (first && second)
        return truth(*first < *second);
    return make({ .operation = Operation::Less, .sort = Sort::Truth, .text = {}, .parts = { left, right } });
}

TermId Terms::atMost(TermId left, TermId right)
{
    if (left == right)
        return truth(true);
    auto const first = valueOf((*this)[left]);
    auto const second = valueOf((*this)[right]);
    if (first && second)
        return truth(*first <= *second);
    return make(
        { .operation = Operation::AtMost, .sort = Sort::Truth, .text = {}, .parts = { left, right } });
}

TermId Terms::equal(TermId left, TermId right)
{
    if (left == right)
        return truth(true);
    auto const first = valueOf((*this)[left]);
    auto const second = valueOf((*this)[right]);
    if (first && second)
        return truth(false); // They would be the same term.
    if ((*this)[left].sort == Sort::Truth)
    {
        if (isTrue(left))
            return right;
        if (isTrue(right))
            return left;
        if (isFalse(left))
            return negation(right);
        if (isFalse(right))
            return negation(left);
    }
    return make({ .operation = Operation::Equal, .sort = Sort::Truth, .text = {}, .parts = { left, right } });
}

TermId Terms::negation(TermId value)
{
    if ((*this)[value].operation == Operation::Not)
        return (*this)[value].parts.front();
    return make({ .operation = Operation::Not, .sort = Sort::Truth, .text = {}, .parts = { value } });
}

TermId Terms::both(TermId left, TermId right)
{
    if (isTrue(left) || isFalse(right) || left == right)
        return right;
    if (isTrue(right) || isFalse(left))
        return left;
    return make({ .operation = Operation::And, .sort = Sort::Truth, .text = {}, .parts = { left, right } });
}

TermId Terms::either(TermId left, TermId right)
{
    if (isFalse(left) || isTrue(right) || left == right)
        return right;
    if (isFalse(right) || isTrue(left))
        return left;
    return make({ .operation = Operation::Or, .sort = Sort::Truth, .text = {}, .parts = { left, right } });
}

TermId Terms::choose(TermId condition, TermId then, TermId otherwise)
{
    if (isTrue(condition) || then == otherwise)
        return then;
    if (isFalse(condition))
        return otherwise;
    auto const sort = (*this)[then].sort;
    return make({ .operation = Operation::Choose,
                  .sort = sort,
                  .text = {},
                  .parts = { condition, then, otherwise } });
}

TermId Terms::apply(std::string function, Sort sort, std::vector<TermId> arguments)
{
    return make({ .operation = Operation::Apply,
                  .sort = sort,
                  .text = std::move(function),
                  .parts = std::move(arguments) });
}

void Terms::always(TermId term, TermId fact)
{
    if (isTrue(fact))
        return;
    auto& facts = _facts[term];
    if (!std::ranges::contains(facts, fact))
        facts.push_back(fact);
}

std::span<TermId const> Terms::factsAbout(TermId term) const
{
    auto const facts = _facts.find(term);
    return facts == _facts.end() ? std::span<TermId const> {} : facts->second;
}

std::string_view Terms::nameOf(TermId term) const
{
    auto const name = _names.find(term);
    return name == _names.end() ? std::string_view {} : name->second;
}

std::vector<TermId> neededFor(Terms const& terms, std::span<TermId const> roots)
{
    auto found = std::set<TermId> {};
    auto open = std::vector<TermId> { roots.begin(), roots.end() };
    while (!open.empty())
    {
        auto const id = open.back();
        open.pop_back();
        if (!found.insert(id).second)
            continue;
        open.append_range(terms[id].parts);
        open.append_range(terms.factsAbout(id));
    }
    return { found.begin(), found.end() };
}

} // namespace endo::verifier
