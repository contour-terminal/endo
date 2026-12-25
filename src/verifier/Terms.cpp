// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <bit>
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

TermId Terms::add(TermId one, TermId other)
{
    auto const first = valueOf((*this)[one]);
    auto const second = valueOf((*this)[other]);
    if (first && second)
        return number(*first + *second);
    if (first == 0)
        return other;
    if (second == 0)
        return one;
    return make({ .operation = Operation::Add, .sort = Sort::Integer, .text = {}, .parts = { one, other } });
}

TermId Terms::subtract(TermId one, TermId other)
{
    auto const first = valueOf((*this)[one]);
    auto const second = valueOf((*this)[other]);
    if (first && second)
        return number(*first - *second);
    if (second == 0)
        return one;
    return make(
        { .operation = Operation::Subtract, .sort = Sort::Integer, .text = {}, .parts = { one, other } });
}

TermId Terms::multiply(TermId one, TermId other)
{
    auto const first = valueOf((*this)[one]);
    auto const second = valueOf((*this)[other]);
    if (first && second)
        return number(*first * *second);
    if (first == 1)
        return other;
    if (second == 1)
        return one;
    return make(
        { .operation = Operation::Multiply, .sort = Sort::Integer, .text = {}, .parts = { one, other } });
}

TermId Terms::quotient(TermId dividend, TermId divisor)
{
    auto const divide = [&](TermId number) {
        return make({ .operation = Operation::Divide,
                      .sort = Sort::Integer,
                      .text = {},
                      .parts = { number, divisor } });
    };
    // For a dividend from 0 on, the solver rounds to zero as well.
    auto const zero = number(0);
    return choose(atMost(zero, dividend), divide(dividend), subtract(zero, divide(subtract(zero, dividend))));
}

TermId Terms::remainder(TermId one, TermId other)
{
    return subtract(one, multiply(other, quotient(one, other)));
}

TermId Terms::less(TermId one, TermId other)
{
    if (one == other)
        return truth(false);
    auto const first = valueOf((*this)[one]);
    auto const second = valueOf((*this)[other]);
    if (first && second)
        return truth(*first < *second);
    return make({ .operation = Operation::Less, .sort = Sort::Truth, .text = {}, .parts = { one, other } });
}

TermId Terms::atMost(TermId one, TermId other)
{
    if (one == other)
        return truth(true);
    auto const first = valueOf((*this)[one]);
    auto const second = valueOf((*this)[other]);
    if (first && second)
        return truth(*first <= *second);
    return make({ .operation = Operation::AtMost, .sort = Sort::Truth, .text = {}, .parts = { one, other } });
}

TermId Terms::equal(TermId one, TermId other)
{
    if (one == other)
        return truth(true);
    auto const first = valueOf((*this)[one]);
    auto const second = valueOf((*this)[other]);
    if (first && second)
        return truth(false); // They would be the same term.
    if ((*this)[one].sort == Sort::Truth)
    {
        if (isTrue(one))
            return other;
        if (isTrue(other))
            return one;
        if (isFalse(one))
            return negation(other);
        if (isFalse(other))
            return negation(one);
    }
    return make({ .operation = Operation::Equal, .sort = Sort::Truth, .text = {}, .parts = { one, other } });
}

TermId Terms::negation(TermId value)
{
    if ((*this)[value].operation == Operation::Not)
        return (*this)[value].parts.front();
    return make({ .operation = Operation::Not, .sort = Sort::Truth, .text = {}, .parts = { value } });
}

TermId Terms::both(TermId one, TermId other)
{
    if (isTrue(one) || isFalse(other) || one == other)
        return other;
    if (isTrue(other) || isFalse(one))
        return one;
    return make({ .operation = Operation::And, .sort = Sort::Truth, .text = {}, .parts = { one, other } });
}

TermId Terms::either(TermId one, TermId other)
{
    if (isFalse(one) || isTrue(other) || one == other)
        return other;
    if (isFalse(other) || isTrue(one))
        return one;
    return make({ .operation = Operation::Or, .sort = Sort::Truth, .text = {}, .parts = { one, other } });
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

TermId Terms::floating(Sort sort, double value)
{
    // The sign, the exponent and the fraction, bit by bit, so that nothing is rounded.
    auto const text = [&] {
        if (sort == Sort::Float32)
        {
            auto const bits = std::bit_cast<std::uint32_t>(static_cast<float>(value));
            return std::format(
                "(fp #b{:b} #b{:08b} #b{:023b})", bits >> 31U, (bits >> 23U) & 0xFFU, bits & 0x7F'FFFFU);
        }
        auto const bits = std::bit_cast<std::uint64_t>(value);
        return std::format("(fp #b{:b} #b{:011b} #b{:052b})",
                           bits >> 63U,
                           (bits >> 52U) & 0x7FFU,
                           bits & 0xF'FFFF'FFFF'FFFFU);
    }();
    return make({ .operation = Operation::Theory, .sort = sort, .text = text, .parts = {} });
}

TermId Terms::theory(std::string function, Sort sort, std::vector<TermId> arguments)
{
    return make({ .operation = Operation::Theory,
                  .sort = sort,
                  .text = std::move(function),
                  .parts = std::move(arguments) });
}

TermId Terms::withParts(TermId term, std::vector<TermId> parts)
{
    auto const& [operation, sort, text, before] = (*this)[term];
    if (parts == before)
        return term;
    switch (operation)
    {
        case Operation::Symbol:
        case Operation::Number:
        case Operation::True: return term;
        case Operation::Add: return add(parts.at(0), parts.at(1));
        case Operation::Subtract: return subtract(parts.at(0), parts.at(1));
        case Operation::Multiply: return multiply(parts.at(0), parts.at(1));
        case Operation::Less: return less(parts.at(0), parts.at(1));
        case Operation::AtMost: return atMost(parts.at(0), parts.at(1));
        case Operation::Equal: return equal(parts.at(0), parts.at(1));
        case Operation::Not: return negation(parts.at(0));
        case Operation::And: return both(parts.at(0), parts.at(1));
        case Operation::Or: return either(parts.at(0), parts.at(1));
        case Operation::Choose: return choose(parts.at(0), parts.at(1), parts.at(2));
        case Operation::Divide:
        case Operation::Theory:
        case Operation::Apply: break;
    }
    return make({ .operation = operation, .sort = sort, .text = text, .parts = std::move(parts) });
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
